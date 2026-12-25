/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 * @author Jon Evans <jon@craftyjon.com>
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

#include <api/api_handler_fp_libraries.h>

#include <api/api_utils.h>
#include <footprint.h>
#include <footprint_edit_frame.h>
#include <footprint_library_adapter.h>
#include <kiway.h>
#include <mail_type.h>
#include <pgm_base.h>
#include <project_pcb.h>
#include <settings/settings_manager.h>

#include <api/board/board_types.pb.h>

using namespace kiapi::common::commands;
using kiapi::common::types::LibraryCommandStatus;
using kiapi::common::types::LibraryType;
namespace types = kiapi::board::types;


API_HANDLER_FP_LIBRARIES::API_HANDLER_FP_LIBRARIES( KIWAY* aKiway ) :
        API_HANDLER_LIBRARIES( LIBRARY_TABLE_TYPE::FOOTPRINT ),
        m_kiway( aKiway )
{
    registerHandler<SaveLibraryItem, LibraryCommandStatus>( &API_HANDLER_FP_LIBRARIES::handleSaveLibraryItem );
    registerHandler<DeleteLibraryItem, LibraryCommandStatus>( &API_HANDLER_FP_LIBRARIES::handleDeleteLibraryItem );
}


LIBRARY_MANAGER_ADAPTER* API_HANDLER_FP_LIBRARIES::adapterForProject( PROJECT& aProject ) const
{
    return PROJECT_PCB::FootprintLibAdapter( &aProject );
}


std::vector<wxString> API_HANDLER_FP_LIBRARIES::getItemNames( LIBRARY_MANAGER_ADAPTER& aAdapter,
                                                              const wxString& aNickname ) const
{
    return static_cast<FOOTPRINT_LIBRARY_ADAPTER&>( aAdapter ).GetFootprintNames( aNickname, true );
}


// A library footprint whole: what a footprint on a board keeps in its instance goes into the definition
static void packLibraryFootprint( const FOOTPRINT& aFootprint, types::Footprint& aOutput )
{
    google::protobuf::Any     any;
    types::FootprintInstance  instance;

    aFootprint.Serialize( any );
    any.UnpackTo( &instance );

    aOutput = instance.definition();
    *aOutput.mutable_reference_field() = instance.reference_field();
    *aOutput.mutable_value_field() = instance.value_field();
    *aOutput.mutable_datasheet_field() = instance.datasheet_field();
    *aOutput.mutable_description_field() = instance.description_field();

    types::FootprintAttributes attributes = instance.attributes();
    attributes.set_description( aOutput.attributes().description() );
    attributes.set_keywords( aOutput.attributes().keywords() );
    *aOutput.mutable_attributes() = attributes;

    *aOutput.mutable_overrides() = instance.overrides();
    *aOutput.mutable_symbol_units() = instance.symbol_units();
    aOutput.set_locked( instance.locked() );
    aOutput.set_symbol_sheet_name( instance.symbol_sheet_name() );
    aOutput.set_symbol_sheet_filename( instance.symbol_sheet_filename() );
    aOutput.set_symbol_footprint_filters( instance.symbol_footprint_filters() );
    *aOutput.mutable_variants() = instance.variants();

    if( instance.has_embedded_files() )
        *aOutput.mutable_embedded_files() = instance.embedded_files();
}


// The reverse of packLibraryFootprint(): aFootprint is at the origin, on the front
static bool unpackLibraryFootprint( const types::Footprint& aInput, FOOTPRINT& aFootprint )
{
    types::FootprintInstance instance;

    *instance.mutable_definition() = aInput;
    instance.set_layer( types::BoardLayer::BL_F_Cu );
    instance.set_locked( aInput.locked() );

    if( aInput.has_reference_field() )
        *instance.mutable_reference_field() = aInput.reference_field();

    if( aInput.has_value_field() )
        *instance.mutable_value_field() = aInput.value_field();

    if( aInput.has_datasheet_field() )
        *instance.mutable_datasheet_field() = aInput.datasheet_field();

    if( aInput.has_description_field() )
        *instance.mutable_description_field() = aInput.description_field();

    *instance.mutable_attributes() = aInput.attributes();
    *instance.mutable_overrides() = aInput.overrides();
    *instance.mutable_symbol_units() = aInput.symbol_units();
    instance.set_symbol_sheet_name( aInput.symbol_sheet_name() );
    instance.set_symbol_sheet_filename( aInput.symbol_sheet_filename() );
    instance.set_symbol_footprint_filters( aInput.symbol_footprint_filters() );
    *instance.mutable_variants() = aInput.variants();

    if( aInput.has_embedded_files() )
        *instance.mutable_embedded_files() = aInput.embedded_files();

    google::protobuf::Any any;
    any.PackFrom( instance );

    return aFootprint.Deserialize( any, true );
}


bool API_HANDLER_FP_LIBRARIES::packLibraryItem( const LIB_ID& aId, google::protobuf::Any& aOutput ) const
{
    FOOTPRINT_LIBRARY_ADAPTER* adapter =
            static_cast<FOOTPRINT_LIBRARY_ADAPTER*>( adapterForProject( Pgm().GetSettingsManager().Prj() ) );

    // With the identifiers of its file, which a save writes back; a board takes new ones for what it creates
    std::unique_ptr<FOOTPRINT> footprint( adapter->LoadFootprint( aId, true ) );

    if( !footprint )
        return false;

    types::Footprint definition;
    packLibraryFootprint( *footprint, definition );

    if( !aOutput.PackFrom( definition ) )
        wxFAIL_MSG( wxString::Format( wxT( "Failed to pack footprint '%s'" ), aId.GetUniStringLibId() ) );

    return true;
}


static LibraryCommandStatus libStatus( LibraryCommandStatus::Code aCode, const wxString& aMessage = wxEmptyString )
{
    LibraryCommandStatus status;
    status.set_code( aCode );
    status.set_error_message( aMessage.ToUTF8() );
    return status;
}


// The project's writable footprint library aNickname, loaded if needed; nullptr and aError otherwise
static FOOTPRINT_LIBRARY_ADAPTER* writableLib( const wxString& aNickname, LibraryCommandStatus& aError )
{
    FOOTPRINT_LIBRARY_ADAPTER* adapter = PROJECT_PCB::FootprintLibAdapter( &Pgm().GetSettingsManager().Prj() );
    std::optional<LIB_STATUS>  status = adapter->LoadLibraryEntry( aNickname );

    if( !status )
    {
        aError = libStatus( LibraryCommandStatus::LCS_NOT_FOUND,
                            wxString::Format( "Library '%s' not found", aNickname ) );
    }
    else if( status->load_status != LOAD_STATUS::LOADED )
    {
        aError = libStatus( LibraryCommandStatus::LCS_ERROR,
                            wxString::Format( "Library '%s' could not be read: %s", aNickname,
                                              status->error ? status->error->message : wxString() ) );
    }
    else if( !adapter->IsFootprintLibWritable( aNickname ) )
    {
        aError = libStatus( LibraryCommandStatus::LCS_READ_ONLY,
                            wxString::Format( "Library '%s' is read-only", aNickname ) );
    }
    else
    {
        return adapter;
    }

    return nullptr;
}


wxString API_HANDLER_FP_LIBRARIES::heldByEditor( const LIB_ID& aId ) const
{
    auto editor = m_kiway ? dynamic_cast<FOOTPRINT_EDIT_FRAME*>( m_kiway->Player( FRAME_FOOTPRINT_EDITOR, false ) )
                          : nullptr;

    if( editor && editor->IsFootprintModified( aId ) )
    {
        return wxString::Format( "the footprint editor has unsaved changes to '%s': save or revert them there first",
                                 aId.GetUniStringLibId() );
    }

    return wxEmptyString;
}


void API_HANDLER_FP_LIBRARIES::libraryChanged() const
{
    if( !m_kiway )
        return;

    // The editor reloads its unchanged tabs whose files changed, as after a git pull
    for( FRAME_T frame : { FRAME_FOOTPRINT_EDITOR, FRAME_FOOTPRINT_VIEWER, FRAME_CVPCB } )
    {
        std::string payload;
        m_kiway->ExpressMail( frame, MAIL_RELOAD_LIB, payload );
    }
}


HANDLER_RESULT<LibraryCommandStatus>
API_HANDLER_FP_LIBRARIES::handleSaveLibraryItem( const HANDLER_CONTEXT<SaveLibraryItem>& aCtx )
{
    if( aCtx.Request.type() != LibraryType::LT_FOOTPRINT )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_UNHANDLED );
        return tl::unexpected( e );
    }

    if( std::optional<ApiResponseStatus> busy = CheckForDialog() )
        return tl::unexpected( *busy );

    types::Footprint def;

    if( !aCtx.Request.item().UnpackTo( &def ) )
        return libStatus( LibraryCommandStatus::LCS_ERROR, "item is not a Footprint" );

    const LIB_ID libId = kiapi::common::UnpackLibId( def.id() );

    if( !libId.IsValid() )
        return libStatus( LibraryCommandStatus::LCS_ERROR, "the footprint needs a library nickname and a name" );

    const wxString             nickname = libId.GetUniStringLibNickname();
    const wxString             name = libId.GetUniStringLibItemName();
    LibraryCommandStatus       error;
    FOOTPRINT_LIBRARY_ADAPTER* adapter = writableLib( nickname, error );

    if( !adapter )
        return error;

    if( wxString held = heldByEditor( libId ); !held.IsEmpty() )
        return libStatus( LibraryCommandStatus::LCS_ERROR, held );

    if( !aCtx.Request.overwrite() && adapter->FootprintExists( nickname, name ) )
        return libStatus( LibraryCommandStatus::LCS_ALREADY_EXISTS );

    FOOTPRINT footprint( nullptr );

    if( !unpackLibraryFootprint( def, footprint ) )
        return libStatus( LibraryCommandStatus::LCS_ERROR, "could not unpack the footprint" );

    // A new one gets what the footprint editor gives a new footprint
    if( !def.has_reference_field() )
        footprint.SetReference( wxS( "REF**" ) );

    if( !def.has_value_field() )
        footprint.SetValue( name );

    footprint.SetFPID( LIB_ID( wxEmptyString, name ) );

    try
    {
        if( adapter->SaveFootprint( nickname, &footprint ) != FOOTPRINT_LIBRARY_ADAPTER::SAVE_OK )
            return libStatus( LibraryCommandStatus::LCS_ERROR, "failed to write the library" );
    }
    catch( const IO_ERROR& ioe )
    {
        // The plugin's cache took the footprint before the write failed: back to what the files hold
        adapter->ReloadLibraryEntry( nickname );
        return libStatus( LibraryCommandStatus::LCS_ERROR, ioe.What() );
    }

    libraryChanged();
    return libStatus( LibraryCommandStatus::LCS_OK );
}


HANDLER_RESULT<LibraryCommandStatus>
API_HANDLER_FP_LIBRARIES::handleDeleteLibraryItem( const HANDLER_CONTEXT<DeleteLibraryItem>& aCtx )
{
    if( aCtx.Request.type() != LibraryType::LT_FOOTPRINT )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_UNHANDLED );
        return tl::unexpected( e );
    }

    if( std::optional<ApiResponseStatus> busy = CheckForDialog() )
        return tl::unexpected( *busy );

    const LIB_ID               libId = kiapi::common::UnpackLibId( aCtx.Request.id() );
    const wxString             nickname = libId.GetUniStringLibNickname();
    const wxString             name = libId.GetUniStringLibItemName();
    LibraryCommandStatus       error;
    FOOTPRINT_LIBRARY_ADAPTER* adapter = writableLib( nickname, error );

    if( !adapter )
        return error;

    if( !adapter->FootprintExists( nickname, name ) )
        return libStatus( LibraryCommandStatus::LCS_NOT_FOUND );

    if( wxString held = heldByEditor( libId ); !held.IsEmpty() )
        return libStatus( LibraryCommandStatus::LCS_ERROR, held );

    try
    {
        adapter->DeleteFootprint( nickname, name );
    }
    catch( const IO_ERROR& ioe )
    {
        adapter->ReloadLibraryEntry( nickname );
        return libStatus( LibraryCommandStatus::LCS_ERROR, ioe.What() );
    }

    libraryChanged();
    return libStatus( LibraryCommandStatus::LCS_OK );
}
