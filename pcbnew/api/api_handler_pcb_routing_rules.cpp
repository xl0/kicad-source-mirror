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

/*
 * GetRoutingRules: the design rules as a table.  Every value is asked of DRC_ENGINE::EvalRules(), with placeholder tracks and
 * vias as the interactive router does it.  What is worked out here is only which nets and items need to be asked for: one
 * for all that no rule can tell apart.  Rules with an area or a courtyard get their answer with the placeholders put into it:
 * the outlines divide the board into regions, and any place in one stands for all of it.  Rules that ask for what a
 * placeholder can't have, such as a width, are passed over.  That a table answers as EvalRules() does for the items
 * themselves is what qa/tests/api/test_api_routing_rules.cpp checks.
 */

#include <api/api_handler_pcb.h>
#include <api/api_enums.h>
#include <api/api_pcb_utils.h>
#include <api/api_utils.h>
#include <board.h>
#include <board_design_settings.h>
#include <drc/drc_engine.h>
#include <drc/drc_rule.h>
#include <drc/drc_rule_condition.h>
#include <footprint.h>
#include <geometry/shape_poly_set.h>
#include <netclass.h>
#include <pad.h>
#include <pcb_track.h>
#include <pcbexpr_evaluator.h>
#include <zone.h>

#include <wx/regex.h>

#include <array>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>

using kiapi::common::types::MinOptMax;

namespace
{

/// Where a new track or via can be, as far as areas and courtyards in conditions tell places apart
struct PLACE
{
    uint64_t       layers = ~uint64_t( 0 );    ///< Bits by index of the copper layer
    SHAPE_POLY_SET outline;
    bool           touching = false;           ///< There are conditions that hold for what touches the outline ...
    bool           inside = false;             ///< ... or only for what is all in it
    VECTOR2I       at;                         ///< Well inside
    int            radius = 0;                 ///< So much of it is free around `at`
    int            region = -1;                ///< In the answer, if this place is told there
};


/// Nets that no rule tells apart
struct NET_GROUP
{
    std::vector<NETINFO_ITEM*>            nets;
    wxString                              netclass;
    std::vector<bool>                     answers;  ///< To the questions that the rules' words lead to
    std::vector<std::vector<RoutingSize>> sizes;    ///< By place, then by index of the copper layer

    /// By group of the partners: a net with its partner in a differential pair
    std::map<int, std::pair<NETINFO_ITEM*, NETINFO_ITEM*>> partners;
};


/// What is demanded between a new track or via and something else on one layer.  -1: there is no such distance.
struct DISTANCES
{
    int             copper = -1;
    int             hole = -1;
    int             holeToHole = -1;
    const DRC_RULE* rule = nullptr;        ///< The custom rule copper comes from

    bool operator==( const DISTANCES& ) const = default;

    bool Empty() const { return copper < 0 && hole < 0 && holeToHole < 0; }

    bool Fits( const DISTANCES& aOther ) const
    {
        auto same = []( int a, int b ) { return a < 0 || b < 0 || a == b; };

        return same( copper, aOther.copper ) && same( hole, aOther.hole ) && same( holeToHole, aOther.holeToHole )
               && ( copper < 0 || aOther.copper < 0 || rule == aOther.rule );
    }

    void Fill( const DISTANCES& aOther )
    {
        if( copper < 0 )
        {
            copper = aOther.copper;
            rule = aOther.rule;
        }

        hole = std::max( hole, aOther.hole );
        holeToHole = std::max( holeToHole, aOther.holeToHole );
    }
};

using PROFILE = std::vector<DISTANCES>;    ///< By index of the copper layer


/// Two items of the same kind and net group that differ in none of this get the same answers from the rules
struct ITEM_KEY
{
    RoutingItemKind    kind = RIK_UNKNOWN;
    int                group = 0;
    int                place = 0;          ///< Only for new tracks and vias
    int                partnerGroup = -1;
    KICAD_T            type = TYPE_NOT_INIT;
    int                padType = -1;
    PCB_LAYER_ID       layer = UNDEFINED_LAYER;    ///< As conditions see it: one, whatever it is on
    uint64_t           layers = 0;         ///< Bits by index of the copper layer
    bool               hole = false;
    std::optional<int> localOverride;
    std::optional<int> clearance;
    std::set<int>      tied;               ///< Nets that a net tie joins to it
    std::vector<bool>  conditions;         ///< Of the rules that look at more of an item than this key holds

    auto operator<=>( const ITEM_KEY& ) const = default;
};


/// Items with one answer
struct ITEM_CLASS
{
    std::vector<const BOARD_ITEM*> items;
    std::set<int>                  tied;
    std::vector<PROFILE>           profiles;    ///< By slot()
};


/// A custom rule with a constraint that the table holds
struct RULE
{
    DRC_RULE_CONDITION*           condition = nullptr;
    std::optional<RuleDependence> unresolved;           ///< Why the table can't hold it
    bool                          byViaType = false;    ///< It can tell vias on the board from new ones
    bool                          onlyNets = false;

    std::vector<int>              kindOf;               ///< By net group; the condition can't tell those of one kind apart
    std::vector<int>              examples;             ///< By kind, a net group

    /// With onlyNets, whether it holds: by index of what the other item is, then by relation and the kinds of both.  -1: not known.
    std::vector<std::vector<int8_t>> holds;
};


/// Constraints that the table holds
const std::set<DRC_CONSTRAINT_T> TOLD = {
    CLEARANCE_CONSTRAINT, HOLE_CLEARANCE_CONSTRAINT, HOLE_TO_HOLE_CONSTRAINT, EDGE_CLEARANCE_CONSTRAINT,
    PHYSICAL_CLEARANCE_CONSTRAINT, PHYSICAL_HOLE_CLEARANCE_CONSTRAINT, TRACK_WIDTH_CONSTRAINT, VIA_DIAMETER_CONSTRAINT,
    HOLE_SIZE_CONSTRAINT, ANNULAR_WIDTH_CONSTRAINT, DIFF_PAIR_GAP_CONSTRAINT, DISALLOW_CONSTRAINT
};

/// Those between two items of the board
const std::set<DRC_CONSTRAINT_T> OF_PAIRS = { CLEARANCE_CONSTRAINT, HOLE_CLEARANCE_CONSTRAINT, HOLE_TO_HOLE_CONSTRAINT,
                                              PHYSICAL_CLEARANCE_CONSTRAINT, PHYSICAL_HOLE_CLEARANCE_CONSTRAINT };

/// Constraints on pads that are on the board: what they depend on is known
const std::set<DRC_CONSTRAINT_T> TOLD_OF_PADS = { ZONE_CONNECTION_CONSTRAINT, THERMAL_RELIEF_GAP_CONSTRAINT,
                                                  THERMAL_SPOKE_WIDTH_CONSTRAINT, MIN_RESOLVED_SPOKES_CONSTRAINT };

/// Constraints that bear on tracks and vias in ways a table can't hold
const std::set<DRC_CONSTRAINT_T> NOT_TOLD = {
    CREEPAGE_CONSTRAINT, TRACK_SEGMENT_LENGTH_CONSTRAINT, TRACK_ANGLE_CONSTRAINT, CONNECTION_WIDTH_CONSTRAINT,
    LENGTH_CONSTRAINT, NET_CHAIN_LENGTH_CONSTRAINT, NET_CHAIN_STUB_LENGTH_CONSTRAINT, NET_CHAIN_RETURN_PATH_CONSTRAINT,
    SKEW_CONSTRAINT, DIFF_PAIR_INTRA_SKEW_CONSTRAINT, MAX_UNCOUPLED_CONSTRAINT, VIA_COUNT_CONSTRAINT,
    VIA_DANGLING_CONSTRAINT, HOLE_ASPECT_RATIO_CONSTRAINT, MICROVIA_STACK_DEPTH_CONSTRAINT, ASSERTION_CONSTRAINT
};

const std::set<wxString> AREA_FUNCTIONS = { wxS( "insidearea" ), wxS( "intersectsarea" ), wxS( "intersectskeepout" ),
                                            wxS( "enclosedbyarea" ) };

const std::set<wxString> COURTYARD_FUNCTIONS = { wxS( "insidecourtyard" ),      wxS( "intersectscourtyard" ),
                                                 wxS( "insidefrontcourtyard" ), wxS( "intersectsfrontcourtyard" ),
                                                 wxS( "insidebackcourtyard" ),  wxS( "intersectsbackcourtyard" ) };

/// With more places than this, rules with areas are named as unresolved: each pair of places costs a look at all rules
constexpr size_t MAX_PLACES = 24;


class ROUTING_RULES_TABLE
{
public:
    ROUTING_RULES_TABLE( BOARD* aBoard, DRC_ENGINE* aEngine );

    void Pack( RoutingRules& aOutput );

private:
    enum RELATION { OTHER, PARTNERS, SAME, RELATIONS };

    void readRules();
    void findPlaces();
    void groupNets();
    void studyRules();
    void findSizes();
    void classifyItems();
    void mergeClasses();
    void chooseRegions();

    void            addItem( const BOARD_ITEM* aItem );
    bool            formsRegions( const PCBEXPR_UCODE* aCode ) const;
    void            moveTo( int aPlaceholder, int aPlace );
    std::optional<RuleDependence> dependence( const DRC_RULE_CONDITION* aCondition ) const;

    /// EvalRules(), but of the custom rules only with those that the table can hold
    DRC_CONSTRAINT  eval( DRC_CONSTRAINT_T aType, const BOARD_ITEM* aFirst, const BOARD_ITEM* aSecond, PCB_LAYER_ID aLayer );
    bool            heeds( const DRC_RULE* aRule );
    NETINFO_ITEM*   pick( int aGroup, NETINFO_ITEM* aFrom, const std::set<int>& aTied ) const;

    /// Fills in the answer to a new track or via of aNet, which is in aGroup, at aPlace
    void            ask( std::vector<PROFILE>& aProfiles, RELATION aRelation, int aGroup, bool aVia, int aPlace,
                         NETINFO_ITEM* aNet, BOARD_ITEM* aOther, const ITEM_KEY& aKey );

    std::vector<PROFILE> askAll( const ITEM_KEY& aKey, const BOARD_ITEM* aItem );

    /// Index of the answer to a new track or via of a net group at a place
    size_t slot( RELATION aRelation, int aGroup, bool aVia, int aPlace ) const
    {
        return ( ( aPlace * RELATIONS + aRelation ) * m_groups.size() + aGroup ) * 2 + aVia;
    }

    static bool same( const PROFILE& aFirst, const PROFILE& aSecond, uint64_t aLayers )
    {
        for( size_t ii = 0; ii < aFirst.size(); ++ii )
        {
            if( ( aLayers >> ii & 1 ) && aFirst[ii] != aSecond[ii] )
                return false;
        }

        return true;
    }

    static bool fits( const std::vector<PROFILE>& aFirst, const std::vector<PROFILE>& aSecond );
    static void fill( std::vector<PROFILE>& aFirst, const std::vector<PROFILE>& aSecond );

    void packLayers( google::protobuf::RepeatedField<int>* aOutput, const LSET& aLayers ) const;
    void packClearance( RoutingRules& aOutput, RELATION aRelation, int aGroup, bool aVia, int aFrom, RoutingItemKind aKind,
                        int aTo, std::optional<int> aOtherGroup, std::optional<int> aItemGroup,
                        const PROFILE& aProfile ) const;
    void packKind( RoutingRules& aOutput, int aGroup, bool aVia, int aFrom, RoutingItemKind aKind, int aTo,
                   const std::map<const ITEM_CLASS*, int>& aItemGroups ) const;
    void packSpokes( RoutingRules& aOutput );
    void packUnresolved( RoutingRules& aOutput ) const;

    static int value( const DRC_CONSTRAINT& aConstraint )
    {
        return aConstraint.GetSeverity() == RPT_SEVERITY_IGNORE || !aConstraint.GetValue().HasMin()
                       ? 0
                       : std::max( 0, aConstraint.GetValue().Min() );
    }

private:
    BOARD*                    m_board;
    DRC_ENGINE*               m_engine;
    std::vector<PCB_LAYER_ID> m_layers;       ///< Copper, front to back
    bool                      m_physical;     ///< There are custom rules for physical clearance or ...
    bool                      m_physicalHole; ///< ... physical hole clearance
    bool                      m_drillRules;   ///< There are custom rules for hole to hole

    std::vector<NET_GROUP>                                  m_groups;
    std::map<const NETINFO_ITEM*, int>                      m_groupOf;
    std::set<wxString>                                      m_netLiterals;
    std::set<wxString>                                      m_netFunctions;
    std::map<wxString, std::vector<size_t>>                 m_questionsOf;    ///< By literal, indices in NET_GROUP::answers

    std::unordered_map<const DRC_RULE*, RULE>               m_rules;
    std::vector<std::pair<const RULE*, DRC_CONSTRAINT_T>>   m_itemConditions; ///< That look at more than ITEM_KEY holds

    /// What is being asked, for heeds(); no matter of nets if the group is -1
    struct
    {
        DRC_CONSTRAINT_T  type = NULL_CONSTRAINT;
        int               group = -1;
        int               otherGroup = -1;
        RELATION          relation = OTHER;
        size_t            other = 0;             ///< Index in m_others
        const BOARD_ITEM* items[2] = {};
    } m_asked;

    std::map<std::tuple<KICAD_T, int, RoutingItemKind>, size_t> m_others;
    std::function<bool( const DRC_RULE* )>                  m_heeds = [this]( const DRC_RULE* aRule ) { return heeds( aRule ); };

    std::map<ITEM_KEY, std::vector<const BOARD_ITEM*>>      m_items;

    /// The first one is outside of all areas and courtyards
    std::vector<PLACE>        m_places;
    std::vector<int>          m_sameLayers;            ///< By index of a layer, a number that those no rule tells apart have in common
    bool                      m_tooManyPlaces = false;
    std::set<DRC_CONSTRAINT_T> m_byPlace;              ///< What the rules with areas and courtyards demand

    /// By kind, net group and place, the most common one first
    std::map<std::tuple<RoutingItemKind, int, int>, std::vector<ITEM_CLASS>> m_classes;

    /// [0] is the new item, [1] the other one
    std::array<PCB_TRACK, 2>  m_tracks;
    std::array<PCB_VIA, 2>    m_vias;
};


ROUTING_RULES_TABLE::ROUTING_RULES_TABLE( BOARD* aBoard, DRC_ENGINE* aEngine ) :
        m_board( aBoard ),
        m_engine( aEngine ),
        m_physical( aEngine->HasUserDefinedConstraint( PHYSICAL_CLEARANCE_CONSTRAINT ) ),
        m_physicalHole( aEngine->HasUserDefinedConstraint( PHYSICAL_HOLE_CLEARANCE_CONSTRAINT ) ),
        m_drillRules( aEngine->HasUserDefinedConstraint( HOLE_TO_HOLE_CONSTRAINT ) ),
        m_tracks{ PCB_TRACK( aBoard ), PCB_TRACK( aBoard ) },
        m_vias{ PCB_VIA( aBoard ), PCB_VIA( aBoard ) }
{
    for( PCB_LAYER_ID layer : LSET::AllCuMask( aBoard->GetCopperLayerCount() ).CuStack() )
        m_layers.push_back( layer );

    PLACE& outside = m_places.emplace_back();
    outside.at = VECTOR2I( -pcbIUScale.mmToIU( 1000 ), -pcbIUScale.mmToIU( 1000 ) );
    outside.radius = pcbIUScale.mmToIU( 1 );

    for( PCB_TRACK& track : m_tracks )
        track.SetFlags( ROUTER_TRANSIENT );

    for( PCB_VIA& via : m_vias )
    {
        via.SetFlags( ROUTER_TRANSIENT );
        via.SetViaType( VIATYPE::THROUGH );
    }

    moveTo( 0, 0 );
    moveTo( 1, 0 );

    readRules();
    findPlaces();
    groupNets();
    studyRules();
    findSizes();
    classifyItems();
    mergeClasses();
    chooseRegions();
}


void ROUTING_RULES_TABLE::moveTo( int aPlaceholder, int aPlace )
{
    const PLACE& place = m_places[aPlace];

    // Their size matters only in that they are all inside: rules that ask for it are passed over
    m_tracks[aPlaceholder].SetStart( place.at );
    m_tracks[aPlaceholder].SetEnd( place.at + VECTOR2I( place.radius / 2, 0 ) );
    m_tracks[aPlaceholder].SetWidth( place.radius / 2 );
    m_vias[aPlaceholder].SetPosition( place.at );
    m_vias[aPlaceholder].SetWidth( PADSTACK::ALL_LAYERS, place.radius );
    m_vias[aPlaceholder].SetDrill( place.radius / 2 );
}


bool ROUTING_RULES_TABLE::formsRegions( const PCBEXPR_UCODE* aCode ) const
{
    // With "A" and "B" the area is the other item, or the footprint it's in
    const std::set<wxString> literals = aCode->GetStringLiterals();

    return !m_tooManyPlaces && !literals.contains( wxS( "A" ) ) && !literals.contains( wxS( "B" ) );
}


void ROUTING_RULES_TABLE::findPlaces()
{
    struct AREA
    {
        SHAPE_POLY_SET outline;
        uint64_t       layers = 0;
        bool           touching = false;
        bool           inside = false;
    };

    std::vector<AREA>                       areas;
    std::set<std::pair<wxString, wxString>> seen;
    PCBEXPR_CONTEXT                         context;

    // Several rules, or functions, often ask for the same area
    auto keep =
            [&]( AREA&& aArea )
            {
                if( !aArea.outline.OutlineCount() )
                    return;

                for( AREA& area : areas )
                {
                    if( area.layers == aArea.layers && area.outline.GetHash() == aArea.outline.GetHash() )
                    {
                        area.touching |= aArea.touching;
                        area.inside |= aArea.inside;
                        return;
                    }
                }

                areas.push_back( std::move( aArea ) );
            };

    auto addArea =
            [&]( const wxString& aFunction, const wxString& aArgument )
            {
                if( COURTYARD_FUNCTIONS.contains( aFunction ) )
                {
                    AREA area;
                    area.layers = ~uint64_t( 0 );
                    area.touching = true;

                    for( FOOTPRINT* footprint : m_board->Footprints() )
                    {
                        if( !testFootprintSelector( footprint, aArgument ) )
                            continue;

                        // Front and back are the footprint's own
                        const PCB_LAYER_ID front = footprint->IsFlipped() ? B_CrtYd : F_CrtYd;
                        const PCB_LAYER_ID back = footprint->IsFlipped() ? F_CrtYd : B_CrtYd;

                        if( !aFunction.Contains( wxS( "back" ) ) )
                            area.outline.BooleanAdd( footprint->GetCourtyard( front ) );

                        if( !aFunction.Contains( wxS( "front" ) ) )
                            area.outline.BooleanAdd( footprint->GetCourtyard( back ) );
                    }

                    keep( std::move( area ) );
                }
                else if( AREA_FUNCTIONS.contains( aFunction ) )
                {
                    searchAreas( m_board, aArgument, &context,
                                 [&]( ZONE* aZone )
                                 {
                                     if( aZone )
                                     {
                                         AREA area;
                                         area.outline = aZone->GetBoardOutline();
                                         area.outline.ClearArcs();
                                         area.inside = aFunction == wxS( "enclosedbyarea" );
                                         area.touching = !area.inside;

                                         for( size_t ii = 0; ii < m_layers.size(); ++ii )
                                             area.layers |= uint64_t( aZone->IsOnLayer( m_layers[ii] ) ) << ii;

                                         keep( std::move( area ) );
                                     }

                                     return false;
                                 } );
                }
            };

    for( const std::shared_ptr<DRC_RULE>& rule : m_engine->GetRules() )
    {
        const PCBEXPR_UCODE* code = rule->m_Condition ? rule->m_Condition->GetUcode() : nullptr;

        if( rule->IsImplicit() || !code || !code->HasGeometryDependentFunctions() || !formsRegions( code )
            || std::ranges::none_of( rule->m_Constraints, []( const DRC_CONSTRAINT& c ) { return TOLD.contains( c.m_Type ); } ) )
        {
            continue;
        }

        for( const DRC_CONSTRAINT& constraint : rule->m_Constraints )
            m_byPlace.insert( constraint.m_Type );

        // Which argument belongs to which function isn't known, so all with all: an area too many changes no answer
        for( const wxString& function : code->GetFunctions() )
        {
            for( const wxString& literal : code->GetStringLiterals() )
            {
                if( seen.insert( { function, literal } ).second )
                    addArea( function, literal );
            }
        }
    }

    std::map<std::vector<bool>, int> alike;

    for( size_t ii = 0; ii < m_layers.size(); ++ii )
    {
        std::vector<bool> tests;

        for( const AREA& area : areas )
            tests.push_back( area.layers >> ii & 1 );

        for( const std::shared_ptr<DRC_RULE>& rule : m_engine->GetRules() )
        {
            const PCBEXPR_UCODE* code = rule->m_Condition ? rule->m_Condition->GetUcode() : nullptr;

            tests.push_back( rule->m_LayerCondition.test( m_layers[ii] ) );

            if( code
                && ( code->GetFields().contains( wxS( "layer" ) ) || code->GetFunctions().contains( wxS( "existsonlayer" ) )
                     || code->GetFunctions().contains( wxS( "getfield" ) ) ) )
            {
                for( size_t jj = 0; jj < m_layers.size(); ++jj )
                    tests.push_back( ii == jj );
            }
        }

        m_sameLayers.push_back( alike.try_emplace( tests, alike.size() ).first->second );
    }

    std::map<std::vector<bool>, uint64_t> layersWith;

    for( size_t ii = 0; ii < m_layers.size(); ++ii )
    {
        std::vector<bool> which;

        for( const AREA& area : areas )
            which.push_back( area.layers >> ii & 1 );

        layersWith[which] |= uint64_t( 1 ) << ii;
    }

    for( const auto& [which, layers] : layersWith )
    {
        std::vector<PLACE> cells;

        for( size_t ii = 0; ii < areas.size(); ++ii )
        {
            if( !which[ii] )
                continue;

            std::vector<PLACE> next;
            SHAPE_POLY_SET     rest = areas[ii].outline;

            auto add =
                    [&]( SHAPE_POLY_SET&& aOutline, bool aTouching, bool aInside )
                    {
                        if( aOutline.OutlineCount() )
                        {
                            PLACE& cell = next.emplace_back();
                            cell.layers = layers;
                            cell.outline = std::move( aOutline );
                            cell.touching = aTouching;
                            cell.inside = aInside;
                        }
                    };

            for( PLACE& cell : cells )
            {
                SHAPE_POLY_SET both, without;
                both.BooleanIntersection( cell.outline, areas[ii].outline );
                without.BooleanSubtract( cell.outline, areas[ii].outline );
                rest.BooleanSubtract( cell.outline );

                add( std::move( both ), cell.touching || areas[ii].touching, cell.inside || areas[ii].inside );
                add( std::move( without ), cell.touching, cell.inside );
            }

            add( std::move( rest ), areas[ii].touching, areas[ii].inside );
            cells = std::move( next );

            if( m_places.size() + cells.size() > MAX_PLACES )
            {
                m_places.resize( 1 );
                m_tooManyPlaces = true;
                return;
            }
        }

        for( PLACE& cell : cells )
        {
            // What is too narrow for any track is left out
            for( int distance = pcbIUScale.mmToIU( 0.5 ); distance > pcbIUScale.mmToIU( 0.002 ); distance /= 2 )
            {
                SHAPE_POLY_SET inner = cell.outline;
                inner.Deflate( distance, CORNER_STRATEGY::ALLOW_ACUTE_CORNERS, ARC_LOW_DEF );

                if( inner.OutlineCount() )
                {
                    cell.at = inner.CVertex( 0, 0, -1 );
                    cell.radius = distance / 2;
                    m_places.push_back( std::move( cell ) );
                    break;
                }
            }
        }
    }
}


std::optional<RuleDependence> ROUTING_RULES_TABLE::dependence( const DRC_RULE_CONDITION* aCondition ) const
{
    const PCBEXPR_UCODE* code = aCondition ? aCondition->GetUcode() : nullptr;

    if( !code )
        return std::nullopt;

    if( code->HasGeometryDependentFunctions() && !formsRegions( code ) )
        return RDP_PLACE;

    if( code->GetFunctions().contains( wxS( "fromto" ) ) )
        return RDP_COURSE;

    // Of the fields that a track or via has, those that are the same for all new ones of a net and layer
    static const std::set<wxString> known = { wxS( "netname" ), wxS( "netclass" ),  wxS( "net class" ),    wxS( "type" ),
                                              wxS( "layer" ),   wxS( "layer top" ), wxS( "layer bottom" ), wxS( "via type" ),
                                              wxS( "parent" ),  wxS( "locked" ),    wxS( "componentclass" ) };

    PROPERTY_MANAGER&             properties = PROPERTY_MANAGER::Instance();
    std::optional<RuleDependence> result;

    for( const wxString& field : code->GetFields() )
    {
        if( known.contains( field ) )
            continue;

        if( field == wxS( "net" ) )
        {
            // Whether two items are of one net is asked for each relation.  Groups don't tell nets apart by any other use of it
            static const wxString  end = wxS( "\\.Net(?![A-Za-z_])" );
            static const wxString  equals = wxS( "[[:space:]]*[!=]=[[:space:]]*" );
            static const wxRegEx   anyNet( end, wxRE_ADVANCED | wxRE_ICASE );
            static const wxRegEx   sameNet( wxS( "A" ) + end + equals + wxS( "B" ) + end + wxS( "|B" ) + end + equals + wxS( "A" ) + end,
                                            wxRE_ADVANCED | wxRE_ICASE );

            wxString rest = aCondition->GetExpression();
            sameNet.ReplaceAll( &rest, wxEmptyString );

            if( anyNet.Matches( rest ) )
                return RDP_NET;

            continue;
        }

        for( TYPE_ID type : { TYPE_HASH( PCB_TRACK ), TYPE_HASH( PCB_ARC ), TYPE_HASH( PCB_VIA ) } )
        {
            if( PROPERTY_BASE* property = properties.GetProperty( type, field ) )
            {
                if( property->CoordType() != ORIGIN_TRANSFORMS::NOT_A_COORD || field == wxS( "length" ) )
                    return RDP_PLACE;

                result = RDP_SIZE;
            }
        }
    }

    return result;
}


DRC_CONSTRAINT ROUTING_RULES_TABLE::eval( DRC_CONSTRAINT_T aType, const BOARD_ITEM* aFirst, const BOARD_ITEM* aSecond,
                                          PCB_LAYER_ID aLayer )
{
    m_asked.type = aType;
    m_asked.items[0] = aFirst;
    m_asked.items[1] = aSecond;
    return m_engine->EvalRules( aType, aFirst, aSecond, aLayer, nullptr, nullptr, &m_heeds );
}


bool ROUTING_RULES_TABLE::heeds( const DRC_RULE* aRule )
{
    auto it = m_rules.find( aRule );

    if( it == m_rules.end() )
        return true;

    RULE& rule = it->second;

    if( rule.unresolved || ( rule.byViaType && OF_PAIRS.contains( m_asked.type ) ) )
        return false;

    if( !rule.onlyNets || m_asked.group < 0 )
        return true;

    // With many rules that name nets nearly all the time would go into finding again that a rule names others
    const size_t kinds = rule.examples.size();

    if( rule.holds.size() <= m_asked.other )
        rule.holds.resize( m_asked.other + 1 );

    std::vector<int8_t>& holds = rule.holds[m_asked.other];

    if( holds.empty() )
        holds.resize( RELATIONS * kinds * kinds, -1 );

    int8_t& known = holds[( m_asked.relation * kinds + rule.kindOf[m_asked.group] ) * kinds + rule.kindOf[m_asked.otherGroup]];

    if( known < 0 )
        known = rule.condition->EvaluateFor( m_asked.items[0], m_asked.items[1], m_asked.type, UNDEFINED_LAYER );

    return known;
}


void ROUTING_RULES_TABLE::readRules()
{
    static const std::set<wxString> netFunctions = { wxS( "indiffpair" ), wxS( "innetchain" ), wxS( "innetchainclass" ),
                                                     wxS( "hasnetchain" ) };

    // The implicit rules for differential pairs
    m_netFunctions.insert( wxS( "indiffpair" ) );
    m_netLiterals.insert( wxS( "*" ) );

    for( const std::shared_ptr<DRC_RULE>& rule : m_engine->GetRules() )
    {
        const PCBEXPR_UCODE* code = rule->m_Condition ? rule->m_Condition->GetUcode() : nullptr;

        if( rule->IsImplicit() || !code
            || std::ranges::none_of( rule->m_Constraints, []( const DRC_CONSTRAINT& c ) { return TOLD.contains( c.m_Type ); } ) )
        {
            continue;
        }

        m_rules[rule.get()].condition = rule->m_Condition;

        if( dependence( rule->m_Condition ) )
            continue;

        m_netLiterals.merge( code->GetStringLiterals() );

        for( const wxString& function : code->GetFunctions() )
        {
            if( netFunctions.contains( function ) )
                m_netFunctions.insert( function );
        }
    }
}


void ROUTING_RULES_TABLE::studyRules()
{
    // What ITEM_KEY holds, or what depends on the nets of both items only
    static const std::set<wxString> keyFunctions = { wxS( "indiffpair" ),  wxS( "innetchain" ),  wxS( "innetchainclass" ),
                                                     wxS( "hasnetchain" ), wxS( "hasnetclass" ), wxS( "hasexactnetclass" ),
                                                     wxS( "iscoupleddiffpair" ) };
    static const std::set<wxString> keyFields = { wxS( "netname" ), wxS( "netclass" ), wxS( "type" ), wxS( "layer" ),
                                                  wxS( "pad type" ), wxS( "via type" ) };

    static const std::set<wxString> viaFunctions = { wxS( "ismicrovia" ), wxS( "isblindvia" ), wxS( "isburiedvia" ),
                                                     wxS( "isblindburiedvia" ), wxS( "isstackedvia" ) };
    static const std::set<wxString> viaFields = { wxS( "via type" ), wxS( "layer top" ), wxS( "layer bottom" ) };

    auto meet =
            []( const std::set<wxString>& a, const std::set<wxString>& b )
            {
                return std::ranges::any_of( a, [&]( const wxString& s ) { return b.contains( s ); } );
            };

    const bool otherVias = std::ranges::any_of( m_board->Tracks(),
                                                []( const PCB_TRACK* t )
                                                {
                                                    return t->Type() == PCB_VIA_T
                                                           && static_cast<const PCB_VIA*>( t )->GetViaType() != VIATYPE::THROUGH;
                                                } );

    for( const std::shared_ptr<DRC_RULE>& drcRule : m_engine->GetRules() )
    {
        auto it = m_rules.find( drcRule.get() );

        if( it == m_rules.end() )
            continue;

        RULE&                rule = it->second;
        const PCBEXPR_UCODE* code = rule.condition->GetUcode();

        rule.unresolved = dependence( rule.condition );

        if( rule.unresolved )
            continue;

        rule.byViaType = otherVias && ( meet( code->GetFunctions(), viaFunctions ) || meet( code->GetFields(), viaFields ) );
        rule.onlyNets = rule.condition->DependsOnlyOnNets();

        const bool byClass = !rule.onlyNets || code->GetFields().contains( wxS( "netclass" ) )
                             || code->GetFunctions().contains( wxS( "hasnetclass" ) )
                             || code->GetFunctions().contains( wxS( "hasexactnetclass" ) );
        std::map<std::tuple<bool, wxString, std::vector<bool>>, int> kinds;

        for( size_t ii = 0; ii < m_groups.size(); ++ii )
        {
            const NET_GROUP&  group = m_groups[ii];
            std::vector<bool> answers;

            // Of the net chains it is asked without a literal
            for( const wxString& literal : code->GetStringLiterals() )
            {
                for( size_t question : m_questionsOf[literal] )
                    answers.push_back( group.answers[question] );
            }

            for( size_t question : m_questionsOf[wxEmptyString] )
                answers.push_back( group.answers[question] );

            auto [kind, isNew] = kinds.try_emplace( { group.nets.front()->GetNetCode() <= 0, byClass ? group.netclass : wxString(),
                                                      std::move( answers ) }, (int) rule.examples.size() );

            if( isNew )
                rule.examples.push_back( ii );

            rule.kindOf.push_back( kind->second );
        }

        if( !std::ranges::includes( keyFunctions, code->GetFunctions() )
            || !std::ranges::includes( keyFields, code->GetFields() ) )
        {
            for( const DRC_CONSTRAINT& constraint : drcRule->m_Constraints )
            {
                if( TOLD.contains( constraint.m_Type ) )
                {
                    m_itemConditions.emplace_back( &rule, constraint.m_Type );
                    break;
                }
            }
        }
    }
}


void ROUTING_RULES_TABLE::groupNets()
{
    // What rules can tell of a net besides its class is asked with their own words, by itself
    std::vector<std::unique_ptr<DRC_RULE_CONDITION>> questions;

    auto addQuestion =
            [&]( const wxString& aLiteral, const wxString& aExpression )
            {
                m_questionsOf[aLiteral].push_back( questions.size() );
                questions.push_back( std::make_unique<DRC_RULE_CONDITION>( aExpression ) );
                questions.back()->Compile( nullptr );
            };

    for( const wxString& text : m_netLiterals )
    {
        std::optional<wxString> literal = LIBEVAL::EscapeStringLiteral( text );

        if( !literal )
            continue;

        addQuestion( text, wxString::Format( wxS( "A.NetName == '%s'" ), *literal ) );

        for( const wxString& function : m_netFunctions )
        {
            if( function != wxS( "hasnetchain" ) )
                addQuestion( text, wxString::Format( wxS( "A.%s('%s')" ), function, *literal ) );
        }
    }

    if( m_netFunctions.contains( wxS( "hasnetchain" ) ) )
        addQuestion( wxEmptyString, wxS( "A.hasNetChain()" ) );

    std::map<std::pair<wxString, std::vector<bool>>, int> known;
    PCB_TRACK&                                            track = m_tracks[0];

    for( NETINFO_ITEM* net : m_board->GetNetInfo() )
    {
        track.SetNet( net );

        std::pair<wxString, std::vector<bool>> key( track.GetEffectiveNetClass()->GetName(), {} );

        for( const std::unique_ptr<DRC_RULE_CONDITION>& question : questions )
            key.second.push_back( question->EvaluateFor( &track, nullptr, CLEARANCE_CONSTRAINT, F_Cu ) );

        auto [it, isNew] = known.try_emplace( std::move( key ), (int) m_groups.size() );

        if( isNew )
        {
            NET_GROUP& group = m_groups.emplace_back();
            std::tie( group.netclass, group.answers ) = it->first;
        }

        m_groups[it->second].nets.push_back( net );
        m_groupOf[net] = it->second;
    }

    // Copper without a net stands for its group only if there is nothing else in it
    for( NET_GROUP& group : m_groups )
    {
        if( group.nets.front()->GetNetCode() <= 0 )
            std::rotate( group.nets.begin(), group.nets.begin() + 1, group.nets.end() );
    }

    for( auto& [net, group] : m_groupOf )
    {
        NETINFO_ITEM* partner = m_board->DpCoupledNet( net );

        if( partner && m_groupOf.contains( partner ) )
        {
            m_groups[group].partners.try_emplace( m_groupOf.at( partner ), const_cast<NETINFO_ITEM*>( net ), partner );
        }
    }
}


void ROUTING_RULES_TABLE::findSizes()
{
    auto pack =
            [&]( DRC_CONSTRAINT_T aType, BOARD_ITEM* aItem, BOARD_ITEM* aOther, PCB_LAYER_ID aLayer, MinOptMax* aOutput )
            {
                DRC_CONSTRAINT constraint = eval( aType, aItem, aOther, aLayer );

                if( constraint.GetSeverity() == RPT_SEVERITY_IGNORE )
                    return;

                if( constraint.GetValue().HasMin() )
                    aOutput->set_min( constraint.GetValue().Min() );

                if( constraint.GetValue().HasOpt() )
                    aOutput->set_opt( constraint.GetValue().Opt() );

                if( constraint.GetValue().HasMax() )
                    aOutput->set_max( constraint.GetValue().Max() );
            };

    // Keepouts are areas of their own on the board; that one of them covers a part of a region says nothing of the rest
    auto disallowed =
            [&]( BOARD_ITEM* aItem )
            {
                DRC_CONSTRAINT constraint = eval( DISALLOW_CONSTRAINT, aItem, nullptr, UNDEFINED_LAYER );
                return constraint.m_DisallowFlags && constraint.GetSeverity() != RPT_SEVERITY_IGNORE
                       && !( constraint.GetParentRule() && constraint.GetParentRule()->IsImplicit() );
            };

    PCB_TRACK& track = m_tracks[0];
    PCB_VIA&   via = m_vias[0];

    for( size_t place = 0; place < m_places.size(); ++place )
    {
        moveTo( 0, place );
        moveTo( 1, place );

        for( NET_GROUP& group : m_groups )
        {
            std::vector<RoutingSize>& sizes = group.sizes.emplace_back();

            track.SetNet( group.nets.front() );
            via.SetNet( group.nets.front() );

            via.SetFlags( HOLE_PROXY );
            bool noVias = disallowed( &via );
            via.ClearFlags( HOLE_PROXY );
            noVias |= disallowed( &via );

            for( PCB_LAYER_ID layer : m_layers )
            {
                RoutingSize& size = sizes.emplace_back();

                track.SetLayer( layer );
                pack( TRACK_WIDTH_CONSTRAINT, &track, nullptr, layer, size.mutable_track_width() );
                pack( VIA_DIAMETER_CONSTRAINT, &via, nullptr, layer, size.mutable_via_diameter() );
                pack( HOLE_SIZE_CONSTRAINT, &via, nullptr, UNDEFINED_LAYER, size.mutable_via_drill() );
                pack( ANNULAR_WIDTH_CONSTRAINT, &via, nullptr, layer, size.mutable_annular_width() );

                size.set_no_tracks( disallowed( &track ) );
                size.set_no_vias( noVias );

                if( !group.partners.empty() )
                {
                    auto [net, partner] = group.partners.begin()->second;

                    track.SetNet( net );
                    m_tracks[1].SetNet( partner );
                    m_tracks[1].SetLayer( layer );
                    pack( DIFF_PAIR_GAP_CONSTRAINT, &track, &m_tracks[1], layer, size.mutable_pair_gap() );
                    track.SetNet( group.nets.front() );
                }
            }
        }
    }

    moveTo( 0, 0 );
    moveTo( 1, 0 );
}


NETINFO_ITEM* ROUTING_RULES_TABLE::pick( int aGroup, NETINFO_ITEM* aFrom, const std::set<int>& aTied ) const
{
    NETINFO_ITEM* partner = aFrom ? m_board->DpCoupledNet( aFrom ) : nullptr;

    for( NETINFO_ITEM* net : m_groups[aGroup].nets )
    {
        if( net != aFrom && net != partner && !aTied.contains( net->GetNetCode() ) )
            return net;
    }

    return nullptr;
}


void ROUTING_RULES_TABLE::ask( std::vector<PROFILE>& aProfiles, RELATION aRelation, int aGroup, bool aVia, int aPlace,
                               NETINFO_ITEM* aNet, BOARD_ITEM* aOther, const ITEM_KEY& aKey )
{
    PROFILE&       profile = aProfiles[slot( aRelation, aGroup, aVia, aPlace )];
    const PROFILE* outside = nullptr;
    BOARD_ITEM*    item = aVia ? static_cast<BOARD_ITEM*>( &m_vias[0] ) : &m_tracks[0];
    const uint64_t layers = m_places[aPlace].layers & m_places[aKey.place].layers & aKey.layers;

    if( !layers )
        return;

    // Most of it is no matter of place and known already
    if( aPlace )
        outside = &aProfiles[slot( aRelation, aGroup, aVia, 0 )];
    else if( aKey.place )
        outside = &m_classes.at( { aKey.kind, aKey.group, 0 } ).front().profiles[slot( aRelation, aGroup, aVia, 0 )];

    auto known =
            [&]( DRC_CONSTRAINT_T aType )
            {
                return outside && !m_byPlace.contains( aType );
            };

    moveTo( 0, aPlace );
    m_vias[0].SetNet( aNet );
    m_tracks[0].SetNet( aNet );

    m_asked.group = aGroup;
    m_asked.otherGroup = aKey.group;
    m_asked.relation = aRelation;
    m_asked.other = m_others.try_emplace( { aKey.type, aKey.padType, aKey.kind }, m_others.size() ).first->second;

    DISTANCES everywhere;

    if( aVia && aKey.hole && ( aRelation != SAME || m_drillRules ) && !known( HOLE_TO_HOLE_CONSTRAINT ) )
        everywhere.holeToHole = value( eval( HOLE_TO_HOLE_CONSTRAINT, item, aOther, UNDEFINED_LAYER ) );

    std::vector<int> asked( m_layers.size(), -1 );

    for( size_t ii = 0; ii < m_layers.size(); ++ii )
    {
        PCB_LAYER_ID layer = m_layers[ii];
        DISTANCES&   out = profile[ii];

        if( !( layers >> ii & 1 ) )
            continue;

        if( int& first = asked[m_sameLayers[ii]]; first >= 0 )
        {
            out = profile[first];
            continue;
        }
        else
        {
            first = ii;
        }

        out = everywhere;
        m_tracks[0].SetLayer( layer );

        if( known( HOLE_TO_HOLE_CONSTRAINT ) )
            out.holeToHole = ( *outside )[ii].holeToHole;

        if( aOther == &m_tracks[1] )
            m_tracks[1].SetLayer( layer );

        auto apply =
                [&]( DRC_CONSTRAINT_T aType, int& aValue, const DRC_RULE** aRule )
                {
                    DRC_CONSTRAINT constraint = eval( aType, item, aOther, layer );
                    int            distance = value( constraint );

                    if( distance > aValue )
                    {
                        aValue = distance;

                        if( aRule )
                        {
                            const DRC_RULE* rule = constraint.GetMinRule();
                            *aRule = rule && !rule->IsImplicit() ? rule : nullptr;
                        }
                    }
                };

        if( aKey.kind == RIK_EDGE )
        {
            if( known( EDGE_CLEARANCE_CONSTRAINT ) && known( PHYSICAL_CLEARANCE_CONSTRAINT )
                && known( PHYSICAL_HOLE_CLEARANCE_CONSTRAINT ) )
            {
                out = ( *outside )[ii];
                continue;
            }

            DRC_CONSTRAINT constraint = eval( EDGE_CLEARANCE_CONSTRAINT, aOther, item, UNDEFINED_LAYER );
            out.copper = value( constraint );

            if( DRC_RULE* rule = constraint.GetMinRule(); rule && !rule->IsImplicit() )
                out.rule = rule;

            // The board's outline goes through all layers, what is on Margin does not
            if( aOther->IsOnLayer( Edge_Cuts ) )
            {
                if( m_physical )
                    apply( PHYSICAL_CLEARANCE_CONSTRAINT, out.copper, &out.rule );

                if( m_physicalHole && aVia )
                    apply( PHYSICAL_HOLE_CLEARANCE_CONSTRAINT, out.hole, nullptr );
            }

            continue;
        }

        if( known( CLEARANCE_CONSTRAINT ) && known( PHYSICAL_CLEARANCE_CONSTRAINT ) )
        {
            out.copper = ( *outside )[ii].copper;
            out.rule = ( *outside )[ii].rule;
        }
        else if( aKey.kind != RIK_HOLE )
        {
            if( aRelation != SAME )
                apply( CLEARANCE_CONSTRAINT, out.copper, &out.rule );

            if( m_physical || aKey.type == PCB_BARCODE_T )
                apply( PHYSICAL_CLEARANCE_CONSTRAINT, out.copper, &out.rule );
        }

        if( known( HOLE_CLEARANCE_CONSTRAINT ) && known( PHYSICAL_HOLE_CLEARANCE_CONSTRAINT ) )
        {
            out.hole = ( *outside )[ii].hole;
        }
        else if( aVia || aKey.hole )
        {
            if( aRelation != SAME )
                apply( HOLE_CLEARANCE_CONSTRAINT, out.hole, nullptr );

            if( m_physicalHole )
                apply( PHYSICAL_HOLE_CLEARANCE_CONSTRAINT, out.hole, nullptr );
        }
    }

    m_asked.group = -1;
}


std::vector<PROFILE> ROUTING_RULES_TABLE::askAll( const ITEM_KEY& aKey, const BOARD_ITEM* aItem )
{
    std::vector<PROFILE> profiles( slot( OTHER, 0, false, m_places.size() ), PROFILE( m_layers.size() ) );
    BOARD_ITEM*          other = const_cast<BOARD_ITEM*>( aItem );
    NETINFO_ITEM*        net = m_groups[aKey.group].nets.front();
    NETINFO_ITEM*        partner = nullptr;

    if( aItem && aItem->IsConnected() )
        net = static_cast<const BOARD_CONNECTED_ITEM*>( aItem )->GetNet();

    if( aKey.partnerGroup >= 0 )
        partner = m_board->DpCoupledNet( net );

    for( int place = 0; place < (int) m_places.size(); ++place )
    {
        for( bool via : { false, true } )
        {
            for( int group = 0; group < (int) m_groups.size(); ++group )
            {
                if( NETINFO_ITEM* from = pick( group, net, aKey.tied ) )
                    ask( profiles, OTHER, group, via, place, from, other, aKey );
            }

            if( partner )
                ask( profiles, PARTNERS, aKey.partnerGroup, via, place, partner, other, aKey );

            if( other->IsConnected() && aKey.kind != RIK_EDGE && ( m_physical || m_physicalHole || m_drillRules ) )
                ask( profiles, SAME, aKey.group, via, place, net, other, aKey );
        }
    }

    return profiles;
}


void ROUTING_RULES_TABLE::addItem( const BOARD_ITEM* aItem )
{
    ITEM_KEY key;
    key.type = aItem->Type();
    key.layer = aItem->GetLayer();

    if( aItem->IsOnLayer( Edge_Cuts ) || aItem->IsOnLayer( Margin ) )
    {
        key.kind = RIK_EDGE;
    }
    else if( aItem->Type() == PCB_PAD_T )
    {
        const PAD* pad = static_cast<const PAD*>( aItem );
        key.kind = pad->IsOnCopperLayer() ? RIK_PAD : RIK_HOLE;
        key.padType = (int) pad->GetAttribute();
        key.hole = pad->HasHole();

        if( key.kind == RIK_HOLE && !key.hole )
            return;
    }
    else if( aItem->Type() == PCB_ZONE_T )
    {
        const ZONE* zone = static_cast<const ZONE*>( aItem );

        if( zone->GetIsRuleArea() )
            return;

        key.kind = RIK_ZONE;
        key.padType = zone->IsTeardropArea();
    }
    else
    {
        key.kind = RIK_SHAPE;
    }

    for( size_t ii = 0; ii < m_layers.size(); ++ii )
    {
        if( key.kind == RIK_HOLE || key.kind == RIK_EDGE || aItem->IsOnLayer( m_layers[ii] ) )
            key.layers |= uint64_t( 1 ) << ii;
    }

    if( !key.layers )
        return;

    NETINFO_ITEM* net = nullptr;

    if( aItem->IsConnected() )
    {
        const BOARD_CONNECTED_ITEM* connected = static_cast<const BOARD_CONNECTED_ITEM*>( aItem );
        net = connected->GetNet();
        key.localOverride = connected->GetClearanceOverrides( nullptr );
        key.clearance = connected->GetLocalClearance();
    }

    if( auto it = m_groupOf.find( net && net->GetNetCode() > 0 ? net : m_board->FindNet( 0 ) ); it != m_groupOf.end() )
        key.group = it->second;

    if( NETINFO_ITEM* partner = net ? m_board->DpCoupledNet( net ) : nullptr )
        key.partnerGroup = m_groupOf.at( partner );

    if( const FOOTPRINT* footprint = aItem->GetParentFootprint(); footprint && footprint->IsNetTie() )
        key.tied = footprint->GetNetTieCache( aItem );

    for( auto& [rule, type] : m_itemConditions )
    {
        DRC_RULE_CONDITION*  condition = rule->condition;
        const PCBEXPR_UCODE* code = condition->GetUcode();
        BOARD_ITEM*          item = const_cast<BOARD_ITEM*>( aItem );
        const bool           onePerLayer = code->GetFields().contains( wxS( "layer" ) );

        for( size_t ii = 0; ii < m_layers.size(); ++ii )
        {
            if( !( key.layers >> ii & 1 ) )
                continue;

            if( !code->RequiresPairItems() )
            {
                key.conditions.push_back( condition->EvaluateFor( item, nullptr, type, m_layers[ii] ) );
            }
            else
            {
                for( size_t place = 0; place < m_places.size(); ++place )
                {
                    if( place && !code->HasGeometryDependentFunctions() )
                        break;

                    moveTo( 0, place );
                    m_tracks[0].SetLayer( m_layers[ii] );

                    for( int group : rule->examples )
                    {
                        m_tracks[0].SetNet( m_groups[group].nets.front() );
                        m_vias[0].SetNet( m_groups[group].nets.front() );
                        key.conditions.push_back( condition->EvaluateFor( &m_tracks[0], item, type, m_layers[ii] ) );
                        key.conditions.push_back( condition->EvaluateFor( &m_vias[0], item, type, m_layers[ii] ) );
                    }
                }
            }

            if( !onePerLayer )
                break;
        }
    }

    m_items[std::move( key )].push_back( aItem );
}


void ROUTING_RULES_TABLE::classifyItems()
{
    for( const FOOTPRINT* footprint : m_board->Footprints() )
    {
        for( const PAD* pad : footprint->Pads() )
            addItem( pad );

        for( const BOARD_ITEM* item : footprint->GraphicalItems() )
            addItem( item );

        for( const PCB_FIELD* field : footprint->GetFields() )
        {
            if( field->IsVisible() )
                addItem( field );
        }

        for( const ZONE* zone : footprint->Zones() )
            addItem( zone );
    }

    for( const ZONE* zone : m_board->Zones() )
        addItem( zone );

    for( const BOARD_ITEM* item : m_board->Drawings() )
        addItem( item );
}


bool ROUTING_RULES_TABLE::fits( const std::vector<PROFILE>& aFirst, const std::vector<PROFILE>& aSecond )
{
    for( size_t ii = 0; ii < aFirst.size(); ++ii )
    {
        for( size_t jj = 0; jj < aFirst[ii].size(); ++jj )
        {
            if( !aFirst[ii][jj].Fits( aSecond[ii][jj] ) )
                return false;
        }
    }

    return true;
}


void ROUTING_RULES_TABLE::fill( std::vector<PROFILE>& aFirst, const std::vector<PROFILE>& aSecond )
{
    for( size_t ii = 0; ii < aFirst.size(); ++ii )
    {
        for( size_t jj = 0; jj < aFirst[ii].size(); ++jj )
            aFirst[ii][jj].Fill( aSecond[ii][jj] );
    }
}


void ROUTING_RULES_TABLE::mergeClasses()
{
    // Tracks and vias, one class for each group and place
    for( int place = 0; place < (int) m_places.size(); ++place )
    {
        moveTo( 1, place );

        for( int group = 0; group < (int) m_groups.size(); ++group )
        {
            for( bool via : { false, true } )
            {
                ITEM_KEY key;
                key.kind = via ? RIK_VIA : RIK_TRACK;
                key.type = via ? PCB_VIA_T : PCB_TRACE_T;
                key.group = group;
                key.place = place;
                key.hole = via;
                key.layers = ~uint64_t( 0 );

                BOARD_CONNECTED_ITEM* item = via ? static_cast<BOARD_CONNECTED_ITEM*>( &m_vias[1] ) : &m_tracks[1];
                ITEM_CLASS&           out = m_classes[{ key.kind, group, place }].emplace_back();

                item->SetNet( m_groups[group].nets.front() );
                out.profiles = askAll( key, item );

                for( auto& [partnerGroup, pair] : m_groups[group].partners )
                {
                    item->SetNet( pair.first );

                    for( int from = 0; from < (int) m_places.size(); ++from )
                    {
                        for( bool fromVia : { false, true } )
                            ask( out.profiles, PARTNERS, partnerGroup, fromVia, from, pair.second, item, key );
                    }
                }
            }
        }
    }

    for( auto& [key, items] : m_items )
    {
        std::vector<ITEM_CLASS>& classes = m_classes[{ key.kind, key.group, 0 }];
        ITEM_CLASS               candidate;

        candidate.profiles = askAll( key, items.front() );
        candidate.items = items;
        candidate.tied = key.tied;

        auto it = std::find_if( classes.begin(), classes.end(),
                                [&]( const ITEM_CLASS& c )
                                {
                                    return c.tied == candidate.tied && fits( c.profiles, candidate.profiles );
                                } );

        if( it == classes.end() )
        {
            classes.push_back( std::move( candidate ) );
        }
        else
        {
            fill( it->profiles, candidate.profiles );
            it->items.insert( it->items.end(), items.begin(), items.end() );
        }
    }

    for( auto& [key, classes] : m_classes )
    {
        std::stable_sort( classes.begin(), classes.end(),
                          []( const ITEM_CLASS& a, const ITEM_CLASS& b )
                          {
                              return a.tied.size() != b.tied.size() ? a.tied.size() < b.tied.size()
                                                                    : a.items.size() > b.items.size();
                          } );
    }
}


void ROUTING_RULES_TABLE::chooseRegions()
{
    // Whether all that is told for new tracks and vias at the second place, which isn't outside, is as at the first
    auto alike =
            [&]( int aFirst, int aSecond )
            {
                const uint64_t layers = m_places[aSecond].layers;

                for( const NET_GROUP& group : m_groups )
                {
                    for( size_t ii = 0; ii < m_layers.size(); ++ii )
                    {
                        if( ( layers >> ii & 1 )
                            && group.sizes[aFirst][ii].SerializeAsString() != group.sizes[aSecond][ii].SerializeAsString() )
                        {
                            return false;
                        }
                    }
                }

                const size_t slots = slot( OTHER, 0, false, 1 );

                for( const auto& [key, classes] : m_classes )
                {
                    const auto& [kind, group, place] = key;

                    for( const ITEM_CLASS& itemClass : classes )
                    {
                        for( size_t ii = 0; ii < slots; ++ii )
                        {
                            if( !same( itemClass.profiles[aFirst * slots + ii], itemClass.profiles[aSecond * slots + ii],
                                       layers & m_places[place].layers ) )
                            {
                                return false;
                            }
                        }
                    }

                    if( place != aSecond )
                        continue;

                    const ITEM_CLASS& other = m_classes.at( { kind, group, aFirst } ).front();

                    for( size_t from = 0; from < m_places.size(); ++from )
                    {
                        for( size_t ii = from * slots; ii < ( from + 1 ) * slots; ++ii )
                        {
                            if( !same( other.profiles[ii], classes.front().profiles[ii], layers & m_places[from].layers ) )
                                return false;
                        }
                    }
                }

                return true;
            };

    int regions = 0;

    for( int place = 1; place < (int) m_places.size(); ++place )
    {
        PLACE& mine = m_places[place];

        if( alike( 0, place ) )
            continue;

        auto it = std::find_if( m_places.begin() + 1, m_places.begin() + place,
                                [&]( const PLACE& p )
                                {
                                    return p.region >= 0 && p.layers == mine.layers && p.touching == mine.touching
                                           && p.inside == mine.inside && alike( &p - m_places.data(), place );
                                } );

        if( it != m_places.begin() + place )
            it->outline.BooleanAdd( mine.outline );
        else
            mine.region = regions++;
    }
}


void ROUTING_RULES_TABLE::packLayers( google::protobuf::RepeatedField<int>* aOutput, const LSET& aLayers ) const
{
    if( aLayers.count() < m_layers.size() )
        kiapi::board::PackLayerSet( *aOutput, aLayers );
}


void ROUTING_RULES_TABLE::packClearance( RoutingRules& aOutput, RELATION aRelation, int aGroup, bool aVia, int aFrom,
                                         RoutingItemKind aKind, int aTo, std::optional<int> aOtherGroup,
                                         std::optional<int> aItemGroup, const PROFILE& aProfile ) const
{
    std::vector<std::pair<DISTANCES, LSET>> rows;

    for( size_t ii = 0; ii < aProfile.size(); ++ii )
    {
        if( aProfile[ii].Empty() )
            continue;

        auto it = std::find_if( rows.begin(), rows.end(), [&]( const auto& row ) { return row.first == aProfile[ii]; } );

        if( it == rows.end() )
            it = rows.insert( rows.end(), { aProfile[ii], LSET() } );

        it->second.set( m_layers[ii] );
    }

    for( auto& [distances, layers] : rows )
    {
        RoutingClearance* row = aOutput.add_clearances();

        row->mutable_a()->set_kind( aVia ? RIK_VIA : RIK_TRACK );
        row->mutable_a()->set_group( aGroup );
        row->mutable_b()->set_kind( aKind );

        if( aItemGroup )
            row->mutable_b()->set_item_group( *aItemGroup );
        else if( aOtherGroup )
            row->mutable_b()->set_group( *aOtherGroup );

        if( aFrom )
            row->mutable_a()->set_region( m_places[aFrom].region );

        if( aTo )
            row->mutable_b()->set_region( m_places[aTo].region );

        packLayers( row->mutable_layers(), layers );
        row->set_relation( aRelation == OTHER ? RNR_OTHER : aRelation == PARTNERS ? RNR_PARTNERS : RNR_SAME );

        if( distances.copper >= 0 )
            kiapi::common::PackDistance( *row->mutable_copper(), distances.copper );

        if( distances.hole >= 0 )
            kiapi::common::PackDistance( *row->mutable_hole(), distances.hole );

        if( distances.holeToHole >= 0 )
            kiapi::common::PackDistance( *row->mutable_hole_to_hole(), distances.holeToHole );

        if( distances.rule )
            row->set_rule( distances.rule->m_Name.ToUTF8() );
    }
}


void ROUTING_RULES_TABLE::packSpokes( RoutingRules& aOutput )
{
    struct JOINT
    {
        ZONE_CONNECTION style;
        int             gap = 0;
        int             width = 0;
        int             spokes = 0;

        auto operator<=>( const JOINT& ) const = default;
    };

    auto ask =
            [&]( BOARD_ITEM* aItem, ZONE* aZone, PCB_LAYER_ID aLayer )
            {
                JOINT joint{ m_engine->EvalZoneConnection( aItem, aZone, aLayer ).m_ZoneConnection };

                if( joint.style == ZONE_CONNECTION::THERMAL )
                {
                    joint.gap = value( m_engine->EvalRules( THERMAL_RELIEF_GAP_CONSTRAINT, aItem, aZone, aLayer ) );

                    // As the zone filler does it
                    DRC_CONSTRAINT width = m_engine->EvalRules( THERMAL_SPOKE_WIDTH_CONSTRAINT, aItem, aZone, aLayer );
                    joint.width = std::clamp( width.GetValue().Opt(), width.GetValue().Min(), width.GetValue().Max() );

                    joint.spokes = value( m_engine->EvalRules( MIN_RESOLVED_SPOKES_CONSTRAINT, aItem, aZone, aLayer ) );
                }

                return joint;
            };

    moveTo( 0, 0 );
    std::map<int, std::vector<PAD*>> padsOf;

    for( FOOTPRINT* footprint : m_board->Footprints() )
    {
        for( PAD* pad : footprint->Pads() )
        {
            if( pad->GetNetCode() > 0 && pad->IsOnCopperLayer() )
                padsOf[pad->GetNetCode()].push_back( pad );
        }
    }

    auto pack =
            [&]( const ZONE* aZone, const JOINT& aJoint )
            {
                RoutingSpokes* out = aOutput.add_spokes();

                out->mutable_zone()->set_value( aZone->m_Uuid.AsStdString() );
                out->set_style( ToProtoEnum<ZONE_CONNECTION, kiapi::board::types::ZoneConnectionStyle>( aJoint.style ) );

                if( aJoint.style == ZONE_CONNECTION::THERMAL )
                {
                    kiapi::common::PackDistance( *out->mutable_gap(), aJoint.gap );
                    kiapi::common::PackDistance( *out->mutable_width(), aJoint.width );
                    out->set_min_spokes( aJoint.spokes );
                }

                return out;
            };

    for( ZONE* zone : m_board->Zones() )
    {
        if( zone->GetIsRuleArea() || zone->IsTeardropArea() || !zone->IsOnCopperLayer() || zone->GetNetCode() <= 0 )
            continue;

        std::map<JOINT, std::vector<PAD*>> joints;

        for( PAD* pad : padsOf[zone->GetNetCode()] )
        {
            LSET layers = pad->GetLayerSet() & zone->GetLayerSet() & LSET::AllCuMask();

            // Which layer it is matters only to rules with a layer, and then the first one stands for all
            if( layers.any() && pad->GetBoundingBox().Intersects( zone->GetBoundingBox() ) )
                joints[ask( pad, zone, layers.CuStack().front() )].push_back( pad );
        }

        if( !joints.empty() )
        {
            auto most = std::max_element( joints.begin(), joints.end(),
                                          []( const auto& a, const auto& b )
                                          {
                                              return a.second.size() < b.second.size();
                                          } );

            pack( zone, most->first );

            for( auto it = joints.begin(); it != joints.end(); ++it )
            {
                if( it == most )
                    continue;

                RoutingSpokes* out = pack( zone, it->first );

                for( const PAD* pad : it->second )
                    out->add_pads()->set_value( pad->m_Uuid.AsStdString() );
            }
        }

        // Vias are joined solidly, except in hatched zones
        JOINT joint{ ZONE_CONNECTION::FULL };

        if( zone->GetFillMode() == ZONE_FILL_MODE::HATCH_PATTERN )
        {
            m_vias[0].SetNet( zone->GetNet() );
            joint = ask( &m_vias[0], zone, zone->GetLayerSet().CuStack().front() );
        }

        pack( zone, joint )->set_vias( true );
    }
}


void ROUTING_RULES_TABLE::packUnresolved( RoutingRules& aOutput ) const
{
    for( const std::shared_ptr<DRC_RULE>& rule : m_engine->GetRules() )
    {
        if( rule->IsImplicit() )
            continue;

        const bool ignored = rule->m_Severity == RPT_SEVERITY_IGNORE;
        auto       it = m_rules.find( rule.get() );

        for( const DRC_CONSTRAINT& constraint : rule->m_Constraints )
        {
            std::optional<RuleDependence> reason;

            if( NOT_TOLD.contains( constraint.m_Type ) && !ignored )
            {
                const bool other = constraint.m_Type == ASSERTION_CONSTRAINT || constraint.m_Type == MICROVIA_STACK_DEPTH_CONSTRAINT;
                reason = other ? RDP_UNKNOWN : RDP_COURSE;
            }
            else if( TOLD.contains( constraint.m_Type ) && it != m_rules.end() )
            {
                reason = it->second.unresolved;

                if( !reason && it->second.byViaType && OF_PAIRS.contains( constraint.m_Type ) )
                    reason = RDP_VIA;
            }

            if( !reason )
                continue;

            UnresolvedRule* out = aOutput.add_unresolved();

            out->set_rule( rule->m_Name.ToUTF8() );
            out->set_type( ToProtoEnum<DRC_CONSTRAINT_T, kiapi::board::CustomRuleConstraintType>( constraint.m_Type ) );
            out->set_depends_on( *reason );

            if( rule->m_Condition )
                out->set_condition( rule->m_Condition->GetExpression().ToUTF8() );

            if( ignored )
                continue;

            if( constraint.GetValue().HasMin() )
                out->mutable_value()->set_min( constraint.GetValue().Min() );

            if( constraint.GetValue().HasOpt() )
                out->mutable_value()->set_opt( constraint.GetValue().Opt() );

            if( constraint.GetValue().HasMax() )
                out->mutable_value()->set_max( constraint.GetValue().Max() );
        }
    }
}


void ROUTING_RULES_TABLE::Pack( RoutingRules& aOutput )
{
    for( const NET_GROUP& group : m_groups )
    {
        RoutingNetGroup* out = aOutput.add_groups();

        for( const NETINFO_ITEM* net : group.nets )
            out->add_nets( net->GetNetname().ToUTF8() );

        for( size_t place = 0; place < m_places.size(); ++place )
        {
            if( place && m_places[place].region < 0 )
                continue;

            std::vector<std::pair<std::string, LSET>> sizes;
            bool                                      asOutside = place > 0;

            for( size_t ii = 0; ii < m_layers.size(); ++ii )
            {
                if( !( m_places[place].layers >> ii & 1 ) )
                    continue;

                std::string text = group.sizes[place][ii].SerializeAsString();
                asOutside &= text == group.sizes[0][ii].SerializeAsString();

                auto it = std::find_if( sizes.begin(), sizes.end(),
                                        [&]( const auto& size ) { return size.first == text; } );

                if( it == sizes.end() )
                    it = sizes.insert( sizes.end(), { text, LSET() } );

                it->second.set( m_layers[ii] );
            }

            if( asOutside )
                continue;

            for( const auto& [text, layers] : sizes )
            {
                RoutingSize* size = out->add_sizes();
                size->ParseFromString( text );
                packLayers( size->mutable_layers(), layers );

                if( place )
                    size->set_region( m_places[place].region );
            }
        }
    }

    for( const PLACE& place : m_places )
    {
        if( place.region < 0 )
            continue;

        RoutingRegion* out = aOutput.add_regions();
        LSET           layers;

        for( size_t ii = 0; ii < m_layers.size(); ++ii )
        {
            if( place.layers >> ii & 1 )
                layers.set( m_layers[ii] );
        }

        packLayers( out->mutable_layers(), layers );
        kiapi::common::PackPolySet( *out->mutable_outline(), place.outline );
        out->set_reach( place.touching && place.inside ? RRR_BOTH : place.inside ? RRR_INSIDE : RRR_TOUCHING );
    }

    // Item groups are numbered in the order of their classes
    std::map<const ITEM_CLASS*, int> itemGroups;

    for( const auto& [key, classes] : m_classes )
    {
        for( size_t ii = 0; ii < classes.size(); ++ii )
        {
            if( ii == 0 && classes[ii].tied.empty() )
                continue;

            RoutingItemGroup* out = aOutput.add_items();
            itemGroups[&classes[ii]] = aOutput.items_size() - 1;

            for( const BOARD_ITEM* item : classes[ii].items )
                out->add_items()->set_value( item->m_Uuid.AsStdString() );

            for( int code : classes[ii].tied )
            {
                if( const NETINFO_ITEM* net = m_board->FindNet( code ) )
                    out->add_tied_nets( net->GetNetname().ToUTF8() );
            }
        }
    }

    std::vector<int> told = { 0 };

    for( size_t place = 1; place < m_places.size(); ++place )
    {
        if( m_places[place].region >= 0 )
            told.push_back( place );
    }

    for( int group = 0; group < (int) m_groups.size(); ++group )
    {
        for( bool via : { false, true } )
        {
            for( RoutingItemKind kind : { RIK_TRACK, RIK_VIA, RIK_PAD, RIK_ZONE, RIK_SHAPE, RIK_EDGE, RIK_HOLE } )
            {
                for( int from : told )
                {
                    for( int to : told )
                    {
                        if( to == 0 || kind == RIK_TRACK || kind == RIK_VIA )
                            packKind( aOutput, group, via, from, kind, to, itemGroups );
                    }
                }
            }
        }
    }

    packSpokes( aOutput );
    packUnresolved( aOutput );
}


void ROUTING_RULES_TABLE::packKind( RoutingRules& aOutput, int aGroup, bool aVia, int aFrom, RoutingItemKind aKind, int aTo,
                                    const std::map<const ITEM_CLASS*, int>& aItemGroups ) const
{
    // Of each net group what there is of this kind at this place
    std::vector<std::pair<int, const std::vector<ITEM_CLASS>*>> all;
    bool                                                        asOutside = aFrom || aTo;
    const uint64_t                                              layers = m_places[aFrom].layers & m_places[aTo].layers;

    for( auto it = m_classes.lower_bound( { aKind, 0, 0 } ); it != m_classes.end() && std::get<0>( it->first ) == aKind; ++it )
    {
        const auto& [kind, group, place] = it->first;

        if( place != aTo )
            continue;

        all.emplace_back( group, &it->second );

        const std::vector<ITEM_CLASS>& outside = m_classes.at( { kind, group, 0 } );

        for( size_t ii = 0; ii < outside.size() && asOutside; ++ii )
        {
            for( RELATION relation : { OTHER, PARTNERS, SAME } )
            {
                asOutside &= same( outside[ii].profiles[slot( relation, aGroup, aVia, 0 )],
                                   it->second[ii].profiles[slot( relation, aGroup, aVia, aFrom )], layers );
            }
        }
    }

    if( asOutside || !layers || all.empty() )
        return;

    auto fitsProfile =
            []( const PROFILE& a, const PROFILE& b )
            {
                return std::ranges::equal( a, b, []( const DISTANCES& x, const DISTANCES& y ) { return x.Fits( y ); } );
            };

    for( RELATION relation : { OTHER, PARTNERS, SAME } )
    {
        const size_t index = slot( relation, aGroup, aVia, aFrom );

        // The most common answer goes for the kind as a whole
        std::vector<std::pair<PROFILE, size_t>> common;

        for( const auto& [group, classes] : all )
        {
            for( const ITEM_CLASS& itemClass : *classes )
            {
                const PROFILE& profile = itemClass.profiles[index];

                auto seen = std::find_if( common.begin(), common.end(),
                                          [&]( const auto& c ) { return fitsProfile( c.first, profile ); } );

                if( seen == common.end() )
                    seen = common.insert( common.end(), { profile, 0 } );

                for( size_t ii = 0; ii < profile.size(); ++ii )
                    seen->first[ii].Fill( profile[ii] );

                seen->second++;
            }
        }

        const PROFILE most = std::max_element( common.begin(), common.end(),
                                               []( const auto& a, const auto& b )
                                               {
                                                   return a.second < b.second;
                                               } )->first;

        if( relation == OTHER )
            packClearance( aOutput, relation, aGroup, aVia, aFrom, aKind, aTo, {}, {}, most );

        for( const auto& [group, classes] : all )
        {
            for( const ITEM_CLASS& itemClass : *classes )
            {
                const PROFILE&     profile = itemClass.profiles[index];
                auto               item = aItemGroups.find( &itemClass );
                std::optional<int> itemGroup;
                bool               fallback;

                if( item != aItemGroups.end() )
                    itemGroup = item->second;

                if( relation == OTHER )
                {
                    // An item group must not take the row of its net group
                    fallback = fitsProfile( most, profile )
                               && ( !itemGroup || fitsProfile( most, classes->front().profiles[index] ) );
                }
                else
                {
                    // That there is none of the group's other nets to ask about says nothing of what they'd be told
                    fallback = std::ranges::equal(
                            profile, itemClass.profiles[slot( OTHER, aGroup, aVia, aFrom )],
                            [&]( const DISTANCES& mine, const DISTANCES& others )
                            {
                                if( relation == SAME )
                                {
                                    return mine.copper <= 0 && mine.hole <= 0
                                           && ( mine.holeToHole < 0 || mine.holeToHole == others.holeToHole );
                                }

                                return mine.Empty() || ( !others.Empty() && mine.Fits( others ) );
                            } );
                }

                if( !fallback )
                    packClearance( aOutput, relation, aGroup, aVia, aFrom, aKind, aTo, group, itemGroup, profile );
            }
        }
    }
}

} // namespace


HANDLER_RESULT<RoutingRules> API_HANDLER_PCB::handleGetRoutingRules( const HANDLER_CONTEXT<GetRoutingRules>& aCtx )
{
    if( HANDLER_RESULT<bool> validation = validateDocument( aCtx.Request.board() ); !validation )
        return tl::unexpected( validation.error() );

    if( std::optional<ApiResponseStatus> busy = checkForBusy( true ) )
        return tl::unexpected( *busy );

    if( std::optional<ApiResponseStatus> busy = bringRulesUpToDate() )
        return tl::unexpected( *busy );

    std::shared_ptr<DRC_ENGINE> engine = board()->GetDesignSettings().m_DRCEngine;

    if( !engine || !engine->RulesValid() )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "the custom design rules have errors" );
        return tl::unexpected( e );
    }

    RoutingRules response;
    ROUTING_RULES_TABLE( board(), engine.get() ).Pack( response );
    return response;
}
