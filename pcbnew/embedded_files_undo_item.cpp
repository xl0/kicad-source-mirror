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

#include "embedded_files_undo_item.h"

#include <board.h>
#include <board_commit.h>
#include <embedded_model_extractor.h>
#include <footprint.h>

#include <algorithm>
#include <set>


EMBEDDED_FILES_UNDO_ITEM::EMBEDDED_FILES_UNDO_ITEM(
        std::vector<std::shared_ptr<EMBEDDED_FILES::EMBEDDED_FILE>> aRemoved ) :
        EDA_ITEM( WS_PROXY_UNDO_ITEM_T ),
        m_files( std::move( aRemoved ) ),
        m_removed( true )
{
    SetFlags( UR_TRANSIENT );
}


void EMBEDDED_FILES_UNDO_ITEM::Toggle( BOARD* aBoard )
{
    EMBEDDED_FILES*                 store = aBoard->GetEmbeddedFiles();
    EMBEDDED_MODEL_EXTRACTOR::LINKS links;

    m_restored.resize( m_files.size(), false );

    // Redo runs after the footprints are back on their extracted links, so anything still linked was linked since
    if( !m_removed )
    {
        for( const FOOTPRINT* fp : aBoard->Footprints() )
            EMBEDDED_MODEL_EXTRACTOR::CollectLinks( *fp, aBoard->GetProject(), links );
    }

    for( size_t ii = 0; ii < m_files.size(); ++ii )
    {
        const std::shared_ptr<EMBEDDED_FILES::EMBEDDED_FILE>& file = m_files[ii];
        EMBEDDED_FILES::EMBEDDED_FILE*                        current = store->GetEmbeddedFile( file->name );

        // The hash, not the pointer, since the Embedded Files panel commits copies
        const bool ours = m_restored[ii] && current && current->data_hash == file->data_hash;

        if( m_removed )
        {
            // A file embedded under this name since then is the user's newer choice, one a redo kept is still ours
            m_restored[ii] = !current || ours;

            if( !current )
                store->AddFile( file );
        }
        else if( !ours )
        {
            m_restored[ii] = false;
        }
        else if( !links.Needs( file->name ) )
        {
            store->RemoveFile( file->name );
            m_restored[ii] = false;
        }
    }

    m_removed = !m_removed;
}


EMBEDDED_FILES_CHANGE_ITEM::EMBEDDED_FILES_CHANGE_ITEM( std::map<wxString, CHANGE> aChanges ) :
        EMBEDDED_FILES_UNDO_ITEM( {} ),
        m_changes( std::move( aChanges ) )
{
}


void EMBEDDED_FILES_CHANGE_ITEM::Toggle( BOARD* aBoard )
{
    EMBEDDED_FILES* store = aBoard->GetEmbeddedFiles();

    for( auto& [name, change] : m_changes )
    {
        auto& [target, expected] = change;
        const EMBEDDED_FILES::EMBEDDED_FILE* current = store->GetEmbeddedFile( name );

        // The hash, not the pointer, since the Embedded Files panel commits copies
        if( current && expected ? current->data_hash == expected->data_hash : !current && !expected )
        {
            store->RemoveFile( name );
            store->AddFile( target );
        }

        std::swap( target, expected );
    }
}


std::unique_ptr<EMBEDDED_FILES_CHANGE_ITEM>
UpdateBoardEmbeddedFiles( BOARD* aBoard, const std::vector<FOOTPRINT_CHANGE>& aChanges )
{
    using FILE_PTR = std::shared_ptr<EMBEDDED_FILES::EMBEDDED_FILE>;

    EMBEDDED_FILES*                                        store = aBoard->GetEmbeddedFiles();
    std::map<wxString, EMBEDDED_FILES_CHANGE_ITEM::CHANGE> changes;
    std::vector<FOOTPRINT_CHANGE>                          fileChanges;

    for( const FOOTPRINT_CHANGE& change : aChanges )
    {
        if( change.before && change.after && change.before->EmbeddedFileMap() != change.after->EmbeddedFileMap() )
            fileChanges.push_back( change );
    }

    if( fileChanges.empty() )
        return nullptr;

    // The footprints on the board once all changes are made
    std::set<const FOOTPRINT*> footprints( aBoard->Footprints().begin(), aBoard->Footprints().end() );

    for( const FOOTPRINT_CHANGE& change : aChanges )
        footprints.erase( change.before );

    for( const FOOTPRINT_CHANGE& change : aChanges )
    {
        if( change.after )
            footprints.insert( change.after );
    }

    auto setFile =
            [&]( const wxString& aName, const FILE_PTR& aFile )
            {
                auto     it = store->EmbeddedFileMap().find( aName );
                FILE_PTR current = it != store->EmbeddedFileMap().end() ? it->second : nullptr;

                // Several footprints can change the same file, undo goes back to before the first
                changes.try_emplace( aName, current, nullptr ).first->second.second = aFile;

                store->RemoveFile( aName );
                store->AddFile( aFile );
            };

    for( const FOOTPRINT_CHANGE& change : fileChanges )
    {
        for( const auto& [name, file] : change.after->EmbeddedFileMap() )
        {
            const EMBEDDED_FILES::EMBEDDED_FILE* oldFile = change.before->GetEmbeddedFile( name );
            const EMBEDDED_FILES::EMBEDDED_FILE* boardFile = store->GetEmbeddedFile( name );

            if( file->type != EMBEDDED_FILES::EMBEDDED_FILE::FILE_TYPE::FONT
                && !( oldFile && oldFile->data_hash == file->data_hash )
                && !( boardFile && boardFile->data_hash == file->data_hash ) )
            {
                setFile( name, file );
            }
        }
    }

    // After all replacements, which go before old files
    for( const FOOTPRINT_CHANGE& change : fileChanges )
    {
        EMBEDDED_MODEL_EXTRACTOR::LINKS links;
        EMBEDDED_MODEL_EXTRACTOR::CollectLinks( *change.after, aBoard->GetProject(), links );

        for( const auto& [name, oldFile] : change.before->EmbeddedFileMap() )
        {
            if( oldFile->type == EMBEDDED_FILES::EMBEDDED_FILE::FILE_TYPE::FONT || !links.Needs( name )
                || change.after->GetEmbeddedFile( name ) || store->GetEmbeddedFile( name ) )
            {
                continue;
            }

            // The board's copy would hide the version another footprint has
            bool hidesOther = std::any_of( footprints.begin(), footprints.end(),
                    [&]( const FOOTPRINT* aFootprint )
                    {
                        const EMBEDDED_FILES::EMBEDDED_FILE* other = aFootprint->GetEmbeddedFile( name );
                        return other && other->data_hash != oldFile->data_hash;
                    } );

            if( !hidesOther )
                setFile( name, oldFile );
        }
    }

    if( changes.empty() )
        return nullptr;

    return std::make_unique<EMBEDDED_FILES_CHANGE_ITEM>( std::move( changes ) );
}


void BOARD_COMMIT::updateBoardEmbeddedFiles( PICKED_ITEMS_LIST& aUndoList, int aCommitFlags )
{
    if( m_isFootprintEditor )
        return;

    // An exchanged footprint has the uuid of the one it replaced
    std::map<KIID, FOOTPRINT_CHANGE> byUuid;

    for( const COMMIT_LINE& entry : m_entries )
    {
        if( !entry.m_item || entry.m_item->Type() != PCB_FOOTPRINT_T )
            continue;

        const int         type = entry.m_type & CHT_TYPE;
        FOOTPRINT_CHANGE& change = byUuid[entry.m_item->m_Uuid];

        if( type != CHT_ADD )
            change.before = static_cast<const FOOTPRINT*>( type == CHT_MODIFY ? entry.m_copy : entry.m_item );

        if( type != CHT_REMOVE )
            change.after = static_cast<const FOOTPRINT*>( entry.m_item );
    }

    std::vector<FOOTPRINT_CHANGE> changes;

    for( const auto& [uuid, change] : byUuid )
        changes.push_back( change );

    std::unique_ptr<EMBEDDED_FILES_CHANGE_ITEM> undoItem = UpdateBoardEmbeddedFiles( GetBoard(), changes );

    if( undoItem && !( aCommitFlags & SKIP_UNDO ) )
    {
        ITEM_PICKER itemWrapper( nullptr, undoItem.release(), UNDO_REDO::EMBEDDED_FILES );
        itemWrapper.SetFlags( UR_TRANSIENT );
        aUndoList.PushItem( itemWrapper );
    }
}
