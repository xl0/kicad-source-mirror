/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright (C) 2023 Jon Evans <jon@craftyjon.com>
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

#include <chrono>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <tuple>

#include <api/api_change_scope.h>
#include <api/api_handler_common.h>
#include <api/api_server.h>
#include <api/api_task_scheduler.h>
#include <background_jobs_monitor.h>
#include <build_version.h>
#include <confirm.h>
#include <eda_base_frame.h>
#include <eda_shape.h>
#include <eda_text.h>
#include <frame_type.h>
#include <gestfich.h>
#include <geometry/shape_compound.h>
#include <google/protobuf/empty.pb.h>
#include <kiplatform/ui.h>
#include <kiway.h>
#include <kiway_player.h>
#include <paths.h>
#include <pgm_base.h>
#include <api/api_plugin.h>
#include <api/api_utils.h>
#include <project/net_settings.h>
#include <project/project_file.h>
#include <settings/settings_manager.h>
#include <tracked_files.h>
#include <tool/tool_manager.h>
#include <widgets/kistatusbar.h>
#include <wildcards_and_files_ext.h>
#include <wx_log_utils.h>
#include <wx/app.h>
#include <wx/evtloop.h>
#include <wx/filename.h>
#include <wx/string.h>
#include <wx/timer.h>
#include <wx/utils.h>

using namespace kiapi::common::commands;
using namespace kiapi::common::types;
using google::protobuf::Empty;


/// What the clients say that they are doing, in the status bars.  A line that is not renewed goes by itself.
class CLIENT_ACTIVITIES : public wxTimer
{
public:
    ~CLIENT_ACTIVITIES() override
    {
        Stop();
    }

    void Set( const std::string& aClient, const wxString& aText, int aSeconds )
    {
        const CLOCK::time_point now = CLOCK::now();

        if( aText.IsEmpty() )
        {
            m_lines.erase( aClient );
        }
        else
        {
            LINE& line = m_lines.try_emplace( aClient, LINE{ aText, now, now } ).first->second;

            if( line.text != aText )
                line = LINE{ aText, now, now };

            line.until = now + std::chrono::seconds( aSeconds );
        }

        Notify();
    }

    void Notify() override
    {
        const CLOCK::time_point now = CLOCK::now();
        wxString                shown;
        size_t                  count = 0;

        std::erase_if( m_lines, [&]( const auto& aLine ) { return aLine.second.until < now; } );

        for( const auto& [client, line] : m_lines )
        {
            if( ++count > MOST_SHOWN )
                break;

            const int minutes = std::chrono::duration_cast<std::chrono::minutes>( now - line.since ).count();

            if( !shown.IsEmpty() )
                shown += wxS( "; " );

            shown += minutes ? wxString::Format( _( "%s, %d min" ), line.text, minutes ) : line.text;
        }

        if( m_lines.size() > MOST_SHOWN )
            shown += wxString::Format( _( "; %d more" ), (int) ( m_lines.size() - MOST_SHOWN ) );

        Pgm().GetBackgroundJobMonitor().SetActivity( shown );

        if( m_lines.empty() )
            Stop();
        else if( !IsRunning() )
            Start( 1000 );
    }

private:
    using CLOCK = std::chrono::steady_clock;

    static constexpr size_t MOST_SHOWN = 2;

    struct LINE
    {
        wxString          text;
        CLOCK::time_point since;
        CLOCK::time_point until;
    };

    std::map<std::string, LINE> m_lines;    ///< By the names of the clients
};


API_HANDLER_COMMON::~API_HANDLER_COMMON() = default;


API_HANDLER_COMMON::API_HANDLER_COMMON() :
        API_HANDLER()
{
    registerHandler<commands::GetVersion, GetVersionResponse>( &API_HANDLER_COMMON::handleGetVersion,
                                                               true );
    registerHandler<GetKiCadBinaryPath, PathResponse>(
            &API_HANDLER_COMMON::handleGetKiCadBinaryPath );
    registerHandler<GetPaths, GetPathsResponse>( &API_HANDLER_COMMON::handleGetPaths );
    registerHandler<GetLocale, GetLocaleResponse>( &API_HANDLER_COMMON::handleGetLocale );
    registerHandler<GetNetClasses, NetClassesResponse>( &API_HANDLER_COMMON::handleGetNetClasses );
    registerHandler<SetNetClasses, Empty>( &API_HANDLER_COMMON::handleSetNetClasses );
    registerHandler<GetNetClassAssignments, NetClassAssignmentsResponse>(
            &API_HANDLER_COMMON::handleGetNetClassAssignments );
    registerHandler<SetNetClassAssignments, Empty>( &API_HANDLER_COMMON::handleSetNetClassAssignments );
    registerHandler<Ping, Empty>( &API_HANDLER_COMMON::handlePing, true );
    registerHandler<SetClientActivity, Empty>( &API_HANDLER_COMMON::handleSetClientActivity, true );
    registerHandler<GetTextExtents, types::Box2>( &API_HANDLER_COMMON::handleGetTextExtents );
    registerHandler<GetTextAsShapes, GetTextAsShapesResponse>(
            &API_HANDLER_COMMON::handleGetTextAsShapes );
    registerHandler<ExpandTextVariables, ExpandTextVariablesResponse>(
            &API_HANDLER_COMMON::handleExpandTextVariables );
    registerHandler<GetPluginSettingsPath, StringResponse>(
            &API_HANDLER_COMMON::handleGetPluginSettingsPath );
    registerHandler<GetTextVariables, project::TextVariables>(
            &API_HANDLER_COMMON::handleGetTextVariables );
    registerHandler<SetTextVariables, Empty>(
            &API_HANDLER_COMMON::handleSetTextVariables );
    registerHandler<OpenDocument, OpenDocumentResponse>(
            &API_HANDLER_COMMON::handleOpenDocument );
    registerHandler<CloseDocument, Empty>(
            &API_HANDLER_COMMON::handleCloseDocument );
    registerHandler<CloseAllDocuments, Empty>(
            &API_HANDLER_COMMON::handleCloseAllDocuments );
    registerHandler<CreateDocument, OpenDocumentResponse>(
            &API_HANDLER_COMMON::handleCreateDocument );
    registerHandler<tasks::GetTaskStatus, tasks::TaskStatusResponse>(
            &API_HANDLER_COMMON::handleGetTaskStatus, true );
    registerHandler<OpenEditor, OpenEditorResponse>(
            &API_HANDLER_COMMON::handleOpenEditor );
    registerHandler<CloseEditor, Empty>(
            &API_HANDLER_COMMON::handleCloseEditor );
    registerHandler<GetOpenDocuments, GetOpenDocumentsResponse>(
            &API_HANDLER_COMMON::handleGetOpenDocuments );
    registerHandler<QuitServer, Empty>( &API_HANDLER_COMMON::handleQuitServer );
}


HANDLER_RESULT<GetOpenDocumentsResponse>
API_HANDLER_COMMON::handleGetOpenDocuments( const HANDLER_CONTEXT<GetOpenDocuments>& aCtx )
{
    if( aCtx.Request.type() != types::DOCTYPE_PROJECT )
    {
        if( m_documentTypeOpen && !m_documentTypeOpen( aCtx.Request.type() ) )
            return GetOpenDocumentsResponse();

        return tl::unexpected( kiapi::common::MakeResponseStatus( ApiStatusCode::AS_UNHANDLED ) );
    }

    GetOpenDocumentsResponse response;
    const PROJECT&           project = Pgm().GetSettingsManager().Prj();

    if( !project.IsNullProject() )
    {
        types::DocumentSpecifier* document = response.add_documents();
        document->set_type( types::DOCTYPE_PROJECT );
        kiapi::common::PackProject( *document->mutable_project(), project );
    }

    return response;
}


std::optional<ApiResponseStatus> API_HANDLER_COMMON::checkRequest( const std::string& aTypeName,
                                                                   const ApiRequest&  aRequest )
{
    static const std::set<std::string> changes = { "SetNetClassAssignments", "SetNetClasses", "SetTextVariables" };

    if( !changes.contains( aTypeName ) )
        return std::nullopt;

    const wxString projectFile = Pgm().GetSettingsManager().Prj().GetProjectFullName();

    if( projectFile.IsEmpty() || !TRACKED_FILES::Instance().IsReadOnly( projectFile ) )
        return std::nullopt;

    ApiResponseStatus e;
    e.set_status( ApiStatusCode::AS_BAD_REQUEST );
    e.set_error_message( fmt::format( "read-only: all open documents of '{}' are in an older file format and open "
                                      "read-only; ConvertDocument makes one of them editable, and with it the project",
                                      projectFile.utf8_string() ) );
    return e;
}


HANDLER_RESULT<GetVersionResponse> API_HANDLER_COMMON::handleGetVersion(
        const HANDLER_CONTEXT<commands::GetVersion>& )
{
    GetVersionResponse reply;

    reply.mutable_version()->set_full_version( GetBuildVersion().ToStdString() );

    std::tuple<int, int, int> version = GetMajorMinorPatchTuple();
    reply.mutable_version()->set_major( std::get<0>( version ) );
    reply.mutable_version()->set_minor( std::get<1>( version ) );
    reply.mutable_version()->set_patch( std::get<2>( version ) );

    return reply;
}


HANDLER_RESULT<PathResponse> API_HANDLER_COMMON::handleGetKiCadBinaryPath(
        const HANDLER_CONTEXT<GetKiCadBinaryPath>& aCtx )
{
    wxFileName fn( wxEmptyString, wxString::FromUTF8( aCtx.Request.binary_name() ) );
#ifdef _WIN32
    fn.SetExt( wxT( "exe" ) );
#endif

    wxString path = FindKicadFile( fn.GetFullName() );
    PathResponse reply;
    reply.set_path( path.ToUTF8() );
    return reply;
}


tl::expected<bool, ApiResponseStatus> API_HANDLER_COMMON::validateProject( const ProjectSpecifier& aProject,
                                                                           bool aAllowEmpty )
{
    if( !aAllowEmpty && ( aProject.name().empty() || aProject.path().empty() ) )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "a project name and path must be specified" );
        return tl::unexpected( e );
    }

    const PROJECT& prj = Pgm().GetSettingsManager().Prj();

    if( !aProject.name().empty() && aProject.name() != prj.GetProjectName().utf8_string() )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( fmt::format( "the requested project {} is not open", aProject.name() ) );
        return tl::unexpected( e );
    }

    if( !aProject.path().empty() && !kiapi::common::IsProjectPath( aProject.path(), prj ) )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( fmt::format( "the requested project {} is not open at path {}",
                                          aProject.name(),
                                          aProject.path() ) );
        return tl::unexpected( e );
    }

    return true;
}


HANDLER_RESULT<NetClassesResponse> API_HANDLER_COMMON::handleGetNetClasses( const HANDLER_CONTEXT<GetNetClasses>& aCtx )
{
    if( tl::expected<bool, ApiResponseStatus> result = validateProject( aCtx.Request.project(), true ); !result )
        return tl::unexpected( result.error() );

    NetClassesResponse reply;

    std::shared_ptr<NET_SETTINGS>& netSettings = Pgm().GetSettingsManager().Prj().GetProjectFile().m_NetSettings;

    google::protobuf::Any any;

    netSettings->GetDefaultNetclass()->Serialize( any );

    if( !any.UnpackTo( reply.add_net_classes() ) )
        wxFAIL_MSG( wxT( "Failed to unpack Default netclasss from internal serialization" ) );

    for( const std::shared_ptr<NETCLASS>& netClass : netSettings->GetNetclasses() | std::views::values )
    {
        netClass->Serialize( any );

        if( !any.UnpackTo( reply.add_net_classes() ) )
        {
            wxFAIL_MSG( wxString::Format( wxT( "Failed to unpack netclass %s from internal serialization" ),
                                          netClass->GetName() ) );
        }
    }

    return reply;
}


/// What a project file holds of the settings that the requests change
static std::string netSettingsContent( NET_SETTINGS& aSettings )
{
    std::string content;

    const auto addClass =
            [&]( const NETCLASS& aClass )
            {
                google::protobuf::Any any;
                aClass.Serialize( any );
                content += aClass.GetName().utf8_string() + '\n' + any.value() + '\n';
            };

    addClass( *aSettings.GetDefaultNetclass() );

    for( const auto& [name, netClass] : aSettings.GetNetclasses() )
        addClass( *netClass );

    for( const auto& [net, names] : aSettings.GetNetclassLabelAssignments() )
    {
        content += net.utf8_string() + '\n';

        for( const wxString& name : names )
            content += name.utf8_string() + '\t';
    }

    for( const auto& [matcher, name] : aSettings.GetNetclassPatternAssignments() )
        content += matcher->GetPattern().utf8_string() + '\t' + name.utf8_string() + '\n';

    return content;
}


HANDLER_RESULT<Empty> API_HANDLER_COMMON::handleSetNetClasses( const HANDLER_CONTEXT<SetNetClasses>& aCtx )
{
    if( tl::expected<bool, ApiResponseStatus> result = validateProject( aCtx.Request.project(), true ); !result )
        return tl::unexpected( result.error() );

    if( std::optional<ApiResponseStatus> busy = CheckForDialog() )
        return tl::unexpected( *busy );

    std::shared_ptr<NET_SETTINGS>& netSettings = Pgm().GetSettingsManager().Prj().GetProjectFile().m_NetSettings;

    const std::string                             before = netSettingsContent( *netSettings );
    std::map<wxString, std::shared_ptr<NETCLASS>> netClasses;
    google::protobuf::Any                         any;

    if( aCtx.Request.merge_mode() != MapMergeMode::MMM_REPLACE )
        netClasses = netSettings->GetNetclasses();

    for( const kiapi::common::project::NetClass& ncProto : aCtx.Request.net_classes() )
    {
        wxString name = wxString::FromUTF8( ncProto.name() );
        bool deserialized = false;

        if( any.PackFrom( ncProto ) )
        {
            if( name == wxT( "Default" ) )
            {
                deserialized = netSettings->GetDefaultNetclass()->Deserialize( any );
            }
            else
            {
                if( !netClasses.contains( name ) )
                    netClasses.insert( { name, std::make_shared<NETCLASS>( name, false ) } );

                deserialized = netClasses[name]->Deserialize( any );
            }
        }

        if( !deserialized )
        {
            ApiResponseStatus e;
            e.set_status( ApiStatusCode::AS_BAD_REQUEST );
            e.set_error_message( fmt::format( "could not unpack netclass '{}'", name.ToUTF8().data() ) );
            return tl::unexpected( e );
        }
    }

    netSettings->ClearNetclasses();
    netSettings->SetNetclasses( netClasses );

    if( netSettingsContent( *netSettings ) != before )
        requestNetSettingsNotification();

    return Empty();
}


HANDLER_RESULT<NetClassAssignmentsResponse>
API_HANDLER_COMMON::handleGetNetClassAssignments( const HANDLER_CONTEXT<GetNetClassAssignments>& aCtx )
{
    if( tl::expected<bool, ApiResponseStatus> result = validateProject( aCtx.Request.project() ); !result )
        return tl::unexpected( result.error() );

    std::shared_ptr<NET_SETTINGS>& netSettings = Pgm().GetSettingsManager().Prj().GetProjectFile().m_NetSettings;

    NetClassAssignmentsResponse reply;

    for( const auto& [netName, netclassNames] : netSettings->GetNetclassLabelAssignments() )
    {
        project::NetClassAssignment* assignment = reply.add_assignments();
        assignment->set_net( netName.ToUTF8() );

        for( const wxString& netclassName : netclassNames )
            assignment->add_netclasses( netclassName.ToUTF8() );
    }

    for( const auto& [matcher, netclassName] : netSettings->GetNetclassPatternAssignments() )
    {
        project::NetClassPatternAssignment* pattern = reply.add_pattern_assignments();
        pattern->set_pattern( matcher->GetPattern().ToUTF8() );
        pattern->set_netclass( netclassName.ToUTF8() );
    }

    return reply;
}


HANDLER_RESULT<Empty>
API_HANDLER_COMMON::handleSetNetClassAssignments( const HANDLER_CONTEXT<SetNetClassAssignments>& aCtx )
{
    if( tl::expected<bool, ApiResponseStatus> result = validateProject( aCtx.Request.project() ); !result )
        return tl::unexpected( result.error() );

    if( std::optional<ApiResponseStatus> busy = CheckForDialog() )
        return tl::unexpected( *busy );

    std::shared_ptr<NET_SETTINGS>& netSettings = Pgm().GetSettingsManager().Prj().GetProjectFile().m_NetSettings;

    const std::string               before = netSettingsContent( *netSettings );
    std::set<wxString, std::less<>> knownNetclasses;
    knownNetclasses.insert( NETCLASS::Default );

    for( const wxString& name : netSettings->GetNetclasses() | std::views::keys )
        knownNetclasses.insert( name );

    auto checkNetclassName =
            [&]( const std::string& aName, const char* aKind ) -> std::optional<ApiResponseStatus>
            {
                if( knownNetclasses.contains( wxString::FromUTF8( aName ) ) )
                    return std::nullopt;

                ApiResponseStatus e;
                e.set_status( ApiStatusCode::AS_BAD_REQUEST );
                e.set_error_message( fmt::format( "unknown netclass '{}' in {} assignment", aName, aKind ) );
                return e;
            };

    for( const project::NetClassAssignment& assignment : aCtx.Request.assignments() )
    {
        if( assignment.net().empty() )
        {
            ApiResponseStatus e;
            e.set_status( ApiStatusCode::AS_BAD_REQUEST );
            e.set_error_message( "net name cannot be empty in a netclass assignment" );
            return tl::unexpected( e );
        }

        for( const std::string& netclassName : assignment.netclasses() )
        {
            if( std::optional<ApiResponseStatus> err = checkNetclassName( netclassName, "net" ) )
                return tl::unexpected( *err );
        }

        // The schematic writes these anew from its labels with every update of its connections
        const auto&        present = netSettings->GetNetclassLabelAssignments();
        const auto         it = present.find( wxString::FromUTF8( assignment.net() ) );
        std::set<wxString> netclasses;

        for( const std::string& netclassName : assignment.netclasses() )
            netclasses.insert( wxString::FromUTF8( netclassName ) );

        if( netclasses != ( it == present.end() ? std::set<wxString>() : it->second ) )
        {
            ApiResponseStatus e;
            e.set_status( ApiStatusCode::AS_BAD_REQUEST );
            e.set_error_message( fmt::format( "the assignments of net '{}' come from the labels of the schematic and "
                                              "can't be set: change its labels, or set a pattern assignment with the "
                                              "net's name as the pattern", assignment.net() ) );
            return tl::unexpected( e );
        }
    }

    for( const project::NetClassPatternAssignment& pattern : aCtx.Request.pattern_assignments() )
    {
        if( pattern.pattern().empty() )
        {
            ApiResponseStatus e;
            e.set_status( ApiStatusCode::AS_BAD_REQUEST );
            e.set_error_message( "pattern cannot be empty in a netclass pattern assignment" );
            return tl::unexpected( e );
        }

        if( !pattern.netclass().empty() )
        {
            if( std::optional<ApiResponseStatus> err = checkNetclassName( pattern.netclass(), "pattern" ) )
                return tl::unexpected( *err );
        }
    }

    if( aCtx.Request.merge_mode() == MapMergeMode::MMM_REPLACE )
        netSettings->ClearNetclassPatternAssignments();

    for( const project::NetClassPatternAssignment& pattern : aCtx.Request.pattern_assignments() )
    {
        std::vector<std::pair<std::unique_ptr<EDA_COMBINED_MATCHER>, wxString>> kept;

        for( auto& existing : netSettings->GetNetclassPatternAssignments() )
        {
            if( existing.first->GetPattern() != wxString::FromUTF8( pattern.pattern() ) )
                kept.emplace_back( std::move( existing ) );
        }

        netSettings->SetNetclassPatternAssignments( std::move( kept ) );

        if( !pattern.netclass().empty() )
        {
            netSettings->SetNetclassPatternAssignment( wxString::FromUTF8( pattern.pattern() ),
                                                       wxString::FromUTF8( pattern.netclass() ) );
        }
    }

    netSettings->ClearAllCaches();

    if( netSettingsContent( *netSettings ) != before )
        requestNetSettingsNotification();

    return Empty();
}


HANDLER_RESULT<Empty> API_HANDLER_COMMON::handlePing( const HANDLER_CONTEXT<Ping>& aCtx )
{
    return Empty();
}


HANDLER_RESULT<Empty> API_HANDLER_COMMON::handleSetClientActivity( const HANDLER_CONTEXT<SetClientActivity>& aCtx )
{
    if( !Pgm().IsGUI() )
        return Empty();

    if( !m_activities )
        m_activities = std::make_unique<CLIENT_ACTIVITIES>();

    wxString text = wxString::FromUTF8( aCtx.Request.text() ).BeforeFirst( '\n' ).Trim();

    if( text.length() > 80 )
        text = text.Left( 79 ) + wxS( "\u2026" );

    const int seconds = aCtx.Request.seconds() > 0 ? std::min( aCtx.Request.seconds(), 60 ) : 15;
    m_activities->Set( aCtx.ClientName, text, seconds );

    return Empty();
}


HANDLER_RESULT<types::Box2> API_HANDLER_COMMON::handleGetTextExtents( const HANDLER_CONTEXT<GetTextExtents>& aCtx )
{
    EDA_TEXT text( pcbIUScale );
    google::protobuf::Any any;

    if( !any.PackFrom( aCtx.Request.text() ) || !text.Deserialize( any ) )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "Could not decode text in GetTextExtents message" );
        return tl::unexpected( e );
    }

    types::Box2 response;

    BOX2I bbox = text.GetTextBox( nullptr );
    EDA_ANGLE angle = text.GetTextAngle();

    if( !angle.IsZero() )
        bbox = bbox.GetBoundingBoxRotated( text.GetTextPos(), text.GetTextAngle() );

    response.mutable_position()->set_x_nm( bbox.GetPosition().x );
    response.mutable_position()->set_y_nm( bbox.GetPosition().y );
    response.mutable_size()->set_x_nm( bbox.GetSize().x );
    response.mutable_size()->set_y_nm( bbox.GetSize().y );

    return response;
}


HANDLER_RESULT<GetTextAsShapesResponse> API_HANDLER_COMMON::handleGetTextAsShapes(
        const HANDLER_CONTEXT<GetTextAsShapes>& aCtx )
{
    GetTextAsShapesResponse reply;

    for( const TextOrTextBox& textMsg : aCtx.Request.text() )
    {
        Text dummyText;
        const Text* textPtr = &textMsg.text();

        if( textMsg.has_textbox() )
        {
            dummyText.set_text( textMsg.textbox().text() );
            dummyText.mutable_attributes()->CopyFrom( textMsg.textbox().attributes() );
            textPtr = &dummyText;
        }

        EDA_TEXT text( pcbIUScale );
        google::protobuf::Any any;

        if( !any.PackFrom( *textPtr ) || !text.Deserialize( any ) )
        {
            ApiResponseStatus e;
            e.set_status( ApiStatusCode::AS_BAD_REQUEST );
            e.set_error_message( "Could not decode text in GetTextAsShapes message" );
            return tl::unexpected( e );
        }

        std::shared_ptr<SHAPE_COMPOUND> shapes = text.GetEffectiveTextShape( false );

        TextWithShapes* entry = reply.add_text_with_shapes();
        entry->mutable_text()->CopyFrom( textMsg );

        for( SHAPE* subshape : shapes->Shapes() )
        {
            EDA_SHAPE proxy( *subshape );
            proxy.Serialize( any );
            GraphicShape* shapeMsg = entry->mutable_shapes()->add_shapes();

            if( !any.UnpackTo( shapeMsg ) )
                wxFAIL_MSG( wxT( "Failed to unpack text-as-shapes component from internal serialization" ) );
        }

        if( textMsg.has_textbox() && textMsg.textbox().border_enabled() )
        {
            GraphicShape* border = entry->mutable_shapes()->add_shapes();
            int width = (int) textMsg.textbox().attributes().stroke_width().value_nm();
            border->mutable_attributes()->mutable_stroke()->mutable_width()->set_value_nm( width );
            VECTOR2I tl = UnpackVector2( textMsg.textbox().top_left() );
            VECTOR2I br = UnpackVector2( textMsg.textbox().bottom_right() );

            // top
            PackVector2( *border->mutable_segment()->mutable_start(), tl );
            PackVector2( *border->mutable_segment()->mutable_end(), VECTOR2I( br.x, tl.y ) );

            // right
            border = entry->mutable_shapes()->add_shapes();
            border->mutable_attributes()->mutable_stroke()->mutable_width()->set_value_nm( width );
            PackVector2( *border->mutable_segment()->mutable_start(), VECTOR2I( br.x, tl.y ) );
            PackVector2( *border->mutable_segment()->mutable_end(), br );

            // bottom
            border = entry->mutable_shapes()->add_shapes();
            border->mutable_attributes()->mutable_stroke()->mutable_width()->set_value_nm( width );
            PackVector2( *border->mutable_segment()->mutable_start(), br );
            PackVector2( *border->mutable_segment()->mutable_end(), VECTOR2I( tl.x, br.y ) );

            // left
            border = entry->mutable_shapes()->add_shapes();
            border->mutable_attributes()->mutable_stroke()->mutable_width()->set_value_nm( width );
            PackVector2( *border->mutable_segment()->mutable_start(), VECTOR2I( tl.x, br.y ) );
            PackVector2( *border->mutable_segment()->mutable_end(), tl );
        }
    }

    return reply;
}


HANDLER_RESULT<ExpandTextVariablesResponse> API_HANDLER_COMMON::handleExpandTextVariables(
        const HANDLER_CONTEXT<ExpandTextVariables>& aCtx )
{
    if( !aCtx.Request.has_document() || aCtx.Request.document().type() != DOCTYPE_PROJECT )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_UNHANDLED );
        // No error message, this is a flag that the server should try a different handler
        return tl::unexpected( e );
    }

    ExpandTextVariablesResponse reply;
    PROJECT& project = Pgm().GetSettingsManager().Prj();

    for( const std::string& textMsg : aCtx.Request.text() )
    {
        wxString result = ExpandTextVars( wxString::FromUTF8( textMsg ), &project, INTERNAL );

        if( aCtx.Request.expand_env_vars() )
            result = ExpandEnvVarSubstitutions( result, &project );

        reply.add_text( result.ToUTF8() );
    }

    return reply;
}


HANDLER_RESULT<StringResponse> API_HANDLER_COMMON::handleGetPluginSettingsPath(
        const HANDLER_CONTEXT<GetPluginSettingsPath>& aCtx )
{
    wxString identifier = wxString::FromUTF8( aCtx.Request.identifier() );

    if( identifier.IsEmpty() )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "plugin identifier is missing" );
        return tl::unexpected( e );
    }

    if( !API_PLUGIN::IsValidIdentifier( identifier ) )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "plugin identifier is invalid" );
        return tl::unexpected( e );
    }

    wxFileName path( PATHS::GetUserSettingsPath(), wxEmptyString );
    path.AppendDir( "plugins" );

    // Create the base plugins path if needed, but leave the specific plugin to create its own path
    PATHS::EnsurePathExists( path.GetPath() );

    path.AppendDir( identifier );

    StringResponse reply;
    reply.set_response( path.GetPath() );
    return reply;
}


HANDLER_RESULT<project::TextVariables> API_HANDLER_COMMON::handleGetTextVariables(
        const HANDLER_CONTEXT<GetTextVariables>& aCtx )
{
    if( !aCtx.Request.has_document() || aCtx.Request.document().type() != DOCTYPE_PROJECT )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_UNHANDLED );
        // No error message, this is a flag that the server should try a different handler
        return tl::unexpected( e );
    }

    if( tl::expected<bool, ApiResponseStatus> result = validateProject( aCtx.Request.document().project() );
        !result )
    {
        return tl::unexpected( result.error() );
    }

    const PROJECT& project = Pgm().GetSettingsManager().Prj();

    if( project.IsNullProject() )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_NOT_READY );
        e.set_error_message( "no valid project is loaded, cannot get text variables" );
        return tl::unexpected( e );
    }

    const std::map<wxString, wxString>& vars = project.GetTextVars();

    project::TextVariables reply;
    auto map = reply.mutable_variables();

    for( const auto& [key, value] : vars )
        ( *map )[ std::string( key.ToUTF8() ) ] = value.ToUTF8();

    return reply;
}


HANDLER_RESULT<Empty> API_HANDLER_COMMON::handleSetTextVariables(
    const HANDLER_CONTEXT<SetTextVariables>& aCtx )
{
    if( !aCtx.Request.has_document() || aCtx.Request.document().type() != DOCTYPE_PROJECT )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_UNHANDLED );
        // No error message, this is a flag that the server should try a different handler
        return tl::unexpected( e );
    }

    if( tl::expected<bool, ApiResponseStatus> result = validateProject( aCtx.Request.document().project() );
        !result )
    {
        return tl::unexpected( result.error() );
    }

    PROJECT& project = Pgm().GetSettingsManager().Prj();

    if( project.IsNullProject() )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_NOT_READY );
        e.set_error_message( "no valid project is loaded, cannot set text variables" );
        return tl::unexpected( e );
    }

    if( std::optional<ApiResponseStatus> busy = CheckForDialog() )
        return tl::unexpected( *busy );

    const project::TextVariables& newVars = aCtx.Request.variables();
    std::map<wxString, wxString>& vars = project.GetTextVars();

    if( aCtx.Request.merge_mode() == MapMergeMode::MMM_REPLACE )
        vars.clear();

    for( const auto& [key, value] : newVars.variables() )
        vars[wxString::FromUTF8( key )] = wxString::FromUTF8( value );

    if( !Pgm().GetSettingsManager().SaveProject() )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_INTERNAL_ERROR );
        e.set_error_message( "failed to save project text variables" );
        return tl::unexpected( e );
    }

    return Empty();
}


HANDLER_RESULT<OpenDocumentResponse> API_HANDLER_COMMON::handleOpenDocument(
        const HANDLER_CONTEXT<OpenDocument>& aCtx )
{
    if( !m_openDocumentHandler )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_UNIMPLEMENTED );
        e.set_error_message( "OpenDocument is not available in this KiCad mode" );
        return tl::unexpected( e );
    }

    return m_openDocumentHandler( aCtx.Request );
}


HANDLER_RESULT<Empty> API_HANDLER_COMMON::handleCloseDocument(
        const HANDLER_CONTEXT<CloseDocument>& aCtx )
{
    if( !m_closeDocumentHandler )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_UNIMPLEMENTED );
        e.set_error_message( "CloseDocument is not available in this KiCad mode" );
        return tl::unexpected( e );
    }

    return m_closeDocumentHandler( aCtx.Request );
}


HANDLER_RESULT<OpenDocumentResponse>
API_HANDLER_COMMON::handleCreateDocument( const HANDLER_CONTEXT<CreateDocument>& aCtx )
{
    if( !m_createDocumentHandler )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_UNIMPLEMENTED );
        e.set_error_message( "CreateDocument is not available in this KiCad mode" );
        return tl::unexpected( e );
    }

    return m_createDocumentHandler( aCtx.Request );
}


HANDLER_RESULT<Empty> API_HANDLER_COMMON::handleCloseAllDocuments( const HANDLER_CONTEXT<CloseAllDocuments>& aCtx )
{
    if( !m_closeAllDocumentsHandler )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_UNIMPLEMENTED );
        e.set_error_message( "CloseAllDocuments is not available in this KiCad mode" );
        return tl::unexpected( e );
    }

    return m_closeAllDocumentsHandler( aCtx.Request );
}


HANDLER_RESULT<GetPathsResponse> API_HANDLER_COMMON::handleGetPaths( const HANDLER_CONTEXT<GetPaths>& )
{
    GetPathsResponse reply;

    auto addPath = [&]( types::PathType aType, const wxString& aPath )
    {
        PathEntry* entry = reply.add_paths();
        entry->set_type( aType );
        entry->set_path( aPath.ToUTF8() );
    };

    addPath( types::PATH_USER_PLUGINS, PATHS::GetUserPluginsPath() );
    addPath( types::PATH_USER_TEMPLATES, PATHS::GetUserTemplatesPath() );
    addPath( types::PATH_USER_SETTINGS, PATHS::GetUserSettingsPath() );
    addPath( types::PATH_STOCK_SYMBOLS, PATHS::GetStockSymbolsPath() );
    addPath( types::PATH_STOCK_FOOTPRINTS, PATHS::GetStockFootprintsPath() );
    addPath( types::PATH_STOCK_DESIGN_BLOCKS, PATHS::GetStockDesignBlocksPath() );
    addPath( types::PATH_STOCK_3DMODELS, PATHS::GetStock3dmodelsPath() );
    addPath( types::PATH_STOCK_TEMPLATES, PATHS::GetStockTemplatesPath() );

    return reply;
}


HANDLER_RESULT<GetLocaleResponse> API_HANDLER_COMMON::handleGetLocale(
        const HANDLER_CONTEXT<GetLocale>& )
{
    GetLocaleResponse reply;
    reply.set_locale( Pgm().GetLanguageTag().utf8_str() );

    return reply;
}


HANDLER_RESULT<tasks::TaskStatusResponse> API_HANDLER_COMMON::handleGetTaskStatus(
        const HANDLER_CONTEXT<tasks::GetTaskStatus>& aCtx )
{
    if( !aCtx.Request.has_token() || aCtx.Request.token().value().empty() )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( "no task token provided" );
        return tl::unexpected( e );
    }

    std::optional<tasks::TaskStatusResponse> status =
            API_TASK_SCHEDULER::Instance().GetStatus( aCtx.Request.token().value() );

    if( !status )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_BAD_REQUEST );
        e.set_error_message( fmt::format( "unknown task token {}", aCtx.Request.token().value() ) );
        return tl::unexpected( e );
    }

    return *status;
}


/// An editor the project manager can open in its own process
struct EDITOR_WINDOW
{
    FRAME_T     frame;
    const char* openAction; ///< The project manager's action that opens it
    std::string extension;  ///< Of the project's file it edits; empty for the library editors
};


static HANDLER_RESULT<EDITOR_WINDOW> editorWindow( kiapi::common::types::FrameType aFrame )
{
    switch( aFrame )
    {
    case kiapi::common::types::FT_SCHEMATIC_EDITOR:
        return EDITOR_WINDOW{ FRAME_SCH, "kicad.Control.editSchematic", FILEEXT::KiCadSchematicFileExtension };

    case kiapi::common::types::FT_PCB_EDITOR:
        return EDITOR_WINDOW{ FRAME_PCB_EDITOR, "kicad.Control.editPCB", FILEEXT::KiCadPcbFileExtension };

    case kiapi::common::types::FT_SYMBOL_EDITOR:
        return EDITOR_WINDOW{ FRAME_SCH_SYMBOL_EDITOR, "kicad.Control.editSymbols", "" };

    case kiapi::common::types::FT_FOOTPRINT_EDITOR:
        return EDITOR_WINDOW{ FRAME_FOOTPRINT_EDITOR, "kicad.Control.editFootprints", "" };

    default:
        return tl::unexpected( kiapi::common::MakeResponseStatus( ApiStatusCode::AS_BAD_REQUEST,
                                                                  "not an editor that can be opened or closed" ) );
    }
}


/// The project manager's window, when it is in a state to open and close editors
static HANDLER_RESULT<EDA_BASE_FRAME*> projectManager()
{
    // kicad-cli's app is a console one: it has no top window to ask for
    EDA_BASE_FRAME* frame =
            Pgm().IsGUI() ? dynamic_cast<EDA_BASE_FRAME*>( wxTheApp->GetTopWindow() ) : nullptr;

    // A standalone editor's Kiway would open the other editor inside it
    if( !frame || frame->GetFrameType() != KICAD_MAIN_FRAME_T )
    {
        return tl::unexpected( kiapi::common::MakeResponseStatus( ApiStatusCode::AS_UNIMPLEMENTED,
                                                                  "this needs KiCad's project manager" ) );
    }

    // Under a dialog, or inside a load that yields, an editor may be half open or still in use
    wxEventLoopBase* loop = wxEventLoopBase::GetActive();

    if( !loop || loop != wxTheApp->GetMainLoop() || loop->IsYielding() )
    {
        const std::string dialog = KICAD_API_SERVER::OpenDialog();
        return tl::unexpected( kiapi::common::MakeResponseStatus(
                ApiStatusCode::AS_BUSY,
                dialog.empty() ? "KiCad is busy and cannot respond to API requests right now" : dialog ) );
    }

    return frame;
}


/// What closing waits for, as an answer: a window that asks something does not close, and would say so to nobody
static std::optional<ApiResponseStatus> waitsForAnswer()
{
    // Some dialogs run without an event loop of their own, so projectManager() doesn't see them
    const std::string dialog = KICAD_API_SERVER::OpenDialog();

    if( dialog.empty() )
        return std::nullopt;

    return kiapi::common::MakeResponseStatus( ApiStatusCode::AS_BUSY, dialog );
}


/// False for an editor left untitled, as after a load that failed: only a document of the project has a full path.
static bool holdsDocument( const KIWAY_PLAYER& aEditor )
{
    return wxFileName( aEditor.GetCurrentFileName() ).IsAbsolute();
}


/**
 * Show the board or schematic editor with the project's document.  Unlike the project manager's action this asks nothing,
 * as nobody may be there to answer.
 *
 * @return why it did not open, or an empty string.
 */
static wxString openUnattended( KIWAY& aKiway, const EDITOR_WINDOW& aEditor )
{
    KIWAY_PLAYER* player = aKiway.Player( aEditor.frame, false );
    const bool    created = !player;

    // One that KiCad has loaded without showing it holds the lock on the file, and maybe edits
    if( player && holdsDocument( *player ) )
    {
        player->Show( true );
        return wxEmptyString;
    }

    /// Messages that would come up in a dialog once KiCad is idle
    class COLLECTOR : public wxLog
    {
    public:
        wxString m_text;

    protected:
        void DoLogTextAtLevel( wxLogLevel aLevel, const wxString& aText ) override
        {
            if( aLevel <= wxLOG_Message )
                m_text << aText << wxS( "\n" );
            else if( aLevel >= wxLOG_Debug )
                wxLog::DoLogTextAtLevel( aLevel, aText );
        }
    };

    wxFileName file( aKiway.Prj().GetProjectFullName() );
    file.SetExt( aEditor.extension );

    wxFileName legacy( file );
    legacy.SetExt( FILEEXT::LegacyPcbFileExtension );

    if( aEditor.frame == FRAME_SCH )
    {
        // A project need not name a sheet after itself
        if( wxString firstSheet = aKiway.Prj().GetProjectFile().FirstExistingTopLevelSheetFile(); !firstSheet.IsEmpty() )
            file = firstSheet;

        legacy = file;
        legacy.SetExt( FILEEXT::LegacySchematicFileExtension );
    }

    if( legacy.FileExists() && ( file == legacy || !file.FileExists() ) )
    {
        return wxString::Format( _( "'%s' is in the format of KiCad 5 or older. Open it in KiCad's window, and save it "
                                    "to convert it." ),
                                 legacy.GetFullPath() );
    }

    if( !file.FileExists() )
        return wxString::Format( _( "The project has no '%s'." ), file.GetFullName() );

    if( player && player->IsContentModified() )
    {
        return wxString::Format( _( "The editor is open without the project's '%s', and what is in it is not saved. "
                                    "Close it first." ),
                                 file.GetFullName() );
    }

    COLLECTOR           collector;
    SCOPED_WXLOG_TARGET logTarget( &collector );

    if( created )
        player = aKiway.Player( aEditor.frame, true );

    if( !player )
        return _( "The editor did not open." ) + wxS( " " ) + collector.m_text;

    {
        // The load lets events through
        wxWindowDisabler disabler;

        if( !player->OpenProjectFiles( { file.GetFullPath() }, KICTL_KICAD_ONLY | KICTL_UNATTENDED ) )
        {
            const wxString error = player->GetOpenError();

            // Not closed, which would save the settings of its empty document as the project's.  Deleted at once,
            // since it holds the lock on the file until then.
            if( created )
            {
                player->Destroy();
                delete player;
            }

            return error.IsEmpty() ? _( "The editor did not open." ) + wxS( " " ) + collector.m_text : error;
        }
    }

    player->Show( true );

    if( KISTATUSBAR* statusBar = dynamic_cast<KISTATUSBAR*>( player->GetStatusBar() ) )
        statusBar->AddWarningMessages( "load", collector.m_text );

    return wxEmptyString;
}


HANDLER_RESULT<OpenEditorResponse> API_HANDLER_COMMON::handleOpenEditor( const HANDLER_CONTEXT<OpenEditor>& aCtx )
{
    HANDLER_RESULT<EDITOR_WINDOW> editor = editorWindow( aCtx.Request.frame() );

    if( !editor )
        return tl::unexpected( editor.error() );

    HANDLER_RESULT<EDA_BASE_FRAME*> manager = projectManager();

    if( !manager )
        return tl::unexpected( manager.error() );

    if( aCtx.Request.to_front() )
        API_CHANGE_SCOPE::AllowRaise();

    PROJECT&   project = Pgm().GetSettingsManager().Prj();
    const bool hasDocument = !editor->extension.empty();

    // What the action would ask the user about
    if( hasDocument && project.IsNullProject() )
    {
        return tl::unexpected(
                kiapi::common::MakeResponseStatus( ApiStatusCode::AS_BAD_REQUEST, "no project is open" ) );
    }

    KIWAY_PLAYER* player = ( *manager )->Kiway().Player( editor->frame, false );

    if( hasDocument && !player )
    {
        // A closed window waits for idle time to be deleted, and holds the lock on its file until then
        for( wxWindow* window : wxTopLevelWindows )
        {
            if( EDA_BASE_FRAME* frame = dynamic_cast<EDA_BASE_FRAME*>( window ); frame && frame->IsType( editor->frame ) )
            {
                return tl::unexpected( kiapi::common::MakeResponseStatus( ApiStatusCode::AS_BUSY,
                                                                          "KiCad is busy: the editor is closing" ) );
            }
        }
    }

    const bool opens = !player || !player->IsVisible();

    if( hasDocument && ( opens || !holdsDocument( *player ) ) )
    {
        if( wxString error = openUnattended( ( *manager )->Kiway(), *editor ); !error.IsEmpty() )
        {
            return tl::unexpected( kiapi::common::MakeResponseStatus( ApiStatusCode::AS_BAD_REQUEST,
                                                                      error.Trim().ToStdString( wxConvUTF8 ) ) );
        }
    }

    // Raises it, if that is asked for
    ( *manager )->GetToolManager()->RunAction( editor->openAction );
    player = ( *manager )->Kiway().Player( editor->frame, false );

    if( !player || !player->IsVisible() )
    {
        return tl::unexpected(
                kiapi::common::MakeResponseStatus( ApiStatusCode::AS_INTERNAL_ERROR, "the editor did not open" ) );
    }

#ifdef __WXGTK__
    // Else a panel that was built after the canvas has the keyboard, the schematic's hierarchy for one, and hotkeys do
    // nothing until the user clicks on the canvas
    if( wxWindow* canvas = player->GetToolCanvas(); opens && canvas )
        KIPLATFORM::UI::SetFocusInWindow( canvas, true );
#endif

    OpenEditorResponse response;

    if( hasDocument )
    {
        types::DocumentSpecifier* doc = response.mutable_document();
        kiapi::common::PackProject( *doc->mutable_project(), project );

        if( editor->frame == FRAME_PCB_EDITOR )
        {
            doc->set_type( types::DOCTYPE_PCB );
            doc->set_board_filename( wxFileName( player->GetCurrentFileName() ).GetFullName().ToUTF8() );
        }
        else
        {
            doc->set_type( types::DOCTYPE_SCHEMATIC );
        }
    }

    return response;
}


HANDLER_RESULT<Empty> API_HANDLER_COMMON::handleCloseEditor( const HANDLER_CONTEXT<CloseEditor>& aCtx )
{
    HANDLER_RESULT<EDITOR_WINDOW> editor = editorWindow( aCtx.Request.frame() );

    if( !editor )
        return tl::unexpected( editor.error() );

    HANDLER_RESULT<EDA_BASE_FRAME*> manager = projectManager();

    if( !manager )
        return tl::unexpected( manager.error() );

    if( std::optional<ApiResponseStatus> waits = waitsForAnswer() )
        return tl::unexpected( *waits );

    KIWAY&        kiway = ( *manager )->Kiway();
    KIWAY_PLAYER* player = kiway.Player( editor->frame, false );

    std::optional<DISCARD_UNSAVED_CHANGES> discard;

    if( aCtx.Request.force() )
        discard.emplace();

    // False when the user kept the editor open (the save prompt was cancelled)
    if( !kiway.PlayerClose( editor->frame, aCtx.Request.force() ) )
    {
        return tl::unexpected(
                kiapi::common::MakeResponseStatus( ApiStatusCode::AS_BAD_REQUEST, "the editor was not closed" ) );
    }

    // Closed, the window waits for idle time to be deleted, and holds the lock on its file until then: an
    // OpenEditor coming first would find it locked
    delete player;

    return Empty();
}


HANDLER_RESULT<Empty> API_HANDLER_COMMON::handleQuitServer( const HANDLER_CONTEXT<QuitServer>& aCtx )
{
    HANDLER_RESULT<EDA_BASE_FRAME*> manager = nullptr;

    if( !m_quitHandler )
        manager = projectManager();

    if( !manager )
        return tl::unexpected( manager.error() );

    if( !aCtx.Request.force() && apiServer()->MayHaveUnsavedChanges() )
    {
        return tl::unexpected( kiapi::common::MakeResponseStatus(
                ApiStatusCode::AS_BAD_REQUEST, "an open document has, or may have, unsaved changes; save or close "
                                               "it, or set force to discard them" ) );
    }

    if( m_quitHandler )
    {
        m_quitHandler();
        return Empty();
    }

    if( std::optional<ApiResponseStatus> waits = waitsForAnswer() )
        return tl::unexpected( *waits );

    // As the person would.  After the answer: closing takes the server down, and may ask something
    ( *manager )->CallAfter(
            [frame = *manager, force = aCtx.Request.force()]()
            {
                std::optional<DISCARD_UNSAVED_CHANGES> discard;

                if( force )
                    discard.emplace();

                frame->Close();
            } );

    return Empty();
}
