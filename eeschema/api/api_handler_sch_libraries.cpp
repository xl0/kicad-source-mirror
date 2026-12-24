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

#include <api/api_handler_sch_libraries.h>
#include <api/api_utils.h>

#include <libraries/symbol_library_adapter.h>
#include <pgm_base.h>
#include <project_sch.h>
#include <settings/settings_manager.h>
#include <lib_symbol.h>
#include <api/schematic/schematic_types.pb.h>
#include <wx/app.h>
#include <wx/evtloop.h>

using namespace kiapi::common::commands;
using kiapi::common::types::LibraryCommandStatus;
using kiapi::common::types::LibraryType;


API_HANDLER_SCH_LIBRARIES::API_HANDLER_SCH_LIBRARIES() :
        API_HANDLER_LIBRARIES( LIBRARY_TABLE_TYPE::SYMBOL )
{
    registerHandler<SaveLibraryItem, LibraryCommandStatus>( &API_HANDLER_SCH_LIBRARIES::handleSaveLibraryItem );
    registerHandler<DeleteLibraryItem, LibraryCommandStatus>( &API_HANDLER_SCH_LIBRARIES::handleDeleteLibraryItem );
}


static LibraryCommandStatus libStatus( LibraryCommandStatus::Code aCode, const wxString& aMessage = wxEmptyString )
{
    LibraryCommandStatus status;
    status.set_code( aCode );
    status.set_error_message( aMessage.ToUTF8() );
    return status;
}


// A write frees the library's old symbol, which a dialog (the symbol chooser) may point to
static std::optional<ApiResponseStatus> checkForDialog()
{
    wxEventLoopBase* loop = wxEventLoopBase::GetActive();

    if( !Pgm().IsGUI() || !loop || loop == wxTheApp->GetMainLoop() )
        return std::nullopt;

    ApiResponseStatus e;
    e.set_status( ApiStatusCode::AS_BUSY );
    e.set_error_message( "KiCad has a dialog open and cannot write to a library right now" );
    return e;
}


// Finds the project's writable symbol library aNickname, loading it if needed; nullptr and aError otherwise
static SYMBOL_LIBRARY_ADAPTER* writableLib( const wxString& aNickname, LibraryCommandStatus& aError )
{
    SYMBOL_LIBRARY_ADAPTER*   adapter = PROJECT_SCH::SymbolLibAdapter( &Pgm().GetSettingsManager().Prj() );
    std::optional<LIB_STATUS> status = adapter->LoadLibraryEntry( aNickname );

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
    else if( !adapter->IsWritable( aNickname ) )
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


HANDLER_RESULT<LibraryCommandStatus>
API_HANDLER_SCH_LIBRARIES::handleSaveLibraryItem( const HANDLER_CONTEXT<SaveLibraryItem>& aCtx )
{
    if( aCtx.Request.type() != LibraryType::LT_SYMBOL )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_UNHANDLED );
        return tl::unexpected( e );
    }

    if( std::optional<ApiResponseStatus> busy = checkForDialog() )
        return tl::unexpected( *busy );

    kiapi::schematic::types::SchematicSymbol def;

    if( !aCtx.Request.item().UnpackTo( &def ) )
        return libStatus( LibraryCommandStatus::LCS_ERROR, "item is not a SchematicSymbol" );

    if( def.has_extends() )
        return libStatus( LibraryCommandStatus::LCS_ERROR, "derived symbols cannot be saved" );

    LIB_ID libId = kiapi::common::UnpackLibId( def.id() );

    if( !libId.IsValid() )
        return libStatus( LibraryCommandStatus::LCS_ERROR, "the symbol needs a library nickname and a name" );

    auto symbol = std::make_unique<LIB_SYMBOL>( libId.GetUniStringLibItemName() );

    if( !symbol->Deserialize( def ) )
        return libStatus( LibraryCommandStatus::LCS_ERROR, "could not unpack the symbol" );

    symbol->SetName( libId.GetUniStringLibItemName() );    // Deserialize sets the LIB_ID only

    const wxString          nickname = libId.GetUniStringLibNickname();
    LibraryCommandStatus    error;
    SYMBOL_LIBRARY_ADAPTER* adapter = writableLib( nickname, error );

    if( !adapter )
        return error;

    if( !aCtx.Request.overwrite() && adapter->LoadSymbol( libId ) )
        return libStatus( LibraryCommandStatus::LCS_ALREADY_EXISTS );

    if( adapter->SaveSymbol( nickname, std::move( symbol ) ) != SYMBOL_LIBRARY_ADAPTER::SAVE_OK )
    {
        // The plugin's cache took the symbol before the write failed: back to what the file holds
        adapter->ReloadLibraryEntry( nickname );
        return libStatus( LibraryCommandStatus::LCS_ERROR, "failed to write the library" );
    }

    return libStatus( LibraryCommandStatus::LCS_OK );
}


HANDLER_RESULT<LibraryCommandStatus>
API_HANDLER_SCH_LIBRARIES::handleDeleteLibraryItem( const HANDLER_CONTEXT<DeleteLibraryItem>& aCtx )
{
    if( aCtx.Request.type() != LibraryType::LT_SYMBOL )
    {
        ApiResponseStatus e;
        e.set_status( ApiStatusCode::AS_UNHANDLED );
        return tl::unexpected( e );
    }

    if( std::optional<ApiResponseStatus> busy = checkForDialog() )
        return tl::unexpected( *busy );

    LIB_ID                  libId = kiapi::common::UnpackLibId( aCtx.Request.id() );
    const wxString          nickname = libId.GetUniStringLibNickname();
    const wxString          name = libId.GetUniStringLibItemName();
    LibraryCommandStatus    error;
    SYMBOL_LIBRARY_ADAPTER* adapter = writableLib( nickname, error );

    if( !adapter )
        return error;

    if( !adapter->LoadSymbol( libId ) )
        return libStatus( LibraryCommandStatus::LCS_NOT_FOUND );

    // The library would delete the symbols derived from it as well
    for( LIB_SYMBOL* symbol : adapter->GetSymbols( nickname ) )
    {
        if( std::shared_ptr<LIB_SYMBOL> parent = symbol->GetParent().lock(); parent && parent->GetName() == name )
        {
            return libStatus( LibraryCommandStatus::LCS_ERROR,
                              wxString::Format( "'%s' derives from it: not deleted", symbol->GetName() ) );
        }
    }

    try
    {
        adapter->DeleteSymbol( nickname, name );
    }
    catch( const IO_ERROR& ioe )
    {
        adapter->ReloadLibraryEntry( nickname );
        return libStatus( LibraryCommandStatus::LCS_ERROR, ioe.What() );
    }

    return libStatus( LibraryCommandStatus::LCS_OK );
}


LIBRARY_MANAGER_ADAPTER* API_HANDLER_SCH_LIBRARIES::adapterForProject( PROJECT& aProject ) const
{
    return PROJECT_SCH::SymbolLibAdapter( &aProject );
}


std::vector<wxString> API_HANDLER_SCH_LIBRARIES::getItemNames( LIBRARY_MANAGER_ADAPTER& aAdapter,
                                                               const wxString& aNickname ) const
{
    return static_cast<SYMBOL_LIBRARY_ADAPTER&>( aAdapter ).GetSymbolNames( aNickname );
}


bool API_HANDLER_SCH_LIBRARIES::packLibraryItem( const LIB_ID& aId, google::protobuf::Any& aOutput ) const
{
    SYMBOL_LIBRARY_ADAPTER* adapter =
            static_cast<SYMBOL_LIBRARY_ADAPTER*>( adapterForProject( Pgm().GetSettingsManager().Prj() ) );

    LIB_SYMBOL* libSymbol = adapter->LoadSymbol( aId );

    if( !libSymbol )
        return false;

    // Clients get the inherited drawings resolved, so derived symbols are reported flattened.
    std::unique_ptr<LIB_SYMBOL> flattened;

    if( libSymbol->IsDerived() )
    {
        flattened = libSymbol->Flatten();

        if( flattened )
            flattened->SetParentName( libSymbol->GetParentName() );
    }
    else if( !libSymbol->GetParentName().IsEmpty() )
    {
        wxLogTrace( traceApi, "Cannot resolve the parent of derived symbol '%s'", aId.Format().wx_str() );
    }

    ( flattened ? flattened.get() : libSymbol )->Serialize( aOutput );

    return true;
}
