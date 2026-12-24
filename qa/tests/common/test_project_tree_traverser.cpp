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

#include <qa_utils/file_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>
#include <project_tree_traverser.h>

#include <wx/dir.h>

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;


BOOST_AUTO_TEST_SUITE( ProjectTreeTraverser )


BOOST_AUTO_TEST_CASE( DuplicateToSiblingNamedByPrefix )
{
    KI_TEST::SCOPED_TEMP_DIR tempDir( wxS( "kicad-qa-tree-traverser" ) );
    fs::path                 srcDir = tempDir.Path() / "Board_copy";
    fs::path                 destDir = tempDir.Path() / "Board";

    fs::copy( fs::path( KI_TEST::GetEeschemaTestDataDir() ) / "netlists" / "complex_hierarchy_shared", srcDir,
              fs::copy_options::recursive );
    fs::create_directory( destDir );

    PROJECT_TREE_TRAVERSER traverser( nullptr, FromFsPath( srcDir ), wxS( "Board_copy" ), FromFsPath( destDir ),
                                      wxS( "Board" ) );
    wxDir( FromFsPath( srcDir ) ).Traverse( traverser );

    BOOST_CHECK( traverser.GetErrors().IsEmpty() );
    BOOST_CHECK( fs::exists( destDir / "complex_hierarchy.kicad_sch" ) );
    BOOST_CHECK( fs::exists( destDir / "ampli_ht" / "filter.kicad_sch" ) );
}


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25892
 *
 * The zip archives of the automatic backup belong to the old project and stay with it.
 */
BOOST_AUTO_TEST_CASE( SkipsBackupFolders )
{
    KI_TEST::SCOPED_TEMP_DIR tempDir( wxS( "kicad-qa-tree-traverser" ) );
    // The project's own folder may be named like a backup folder
    fs::path                 srcDir = tempDir.Path() / "Proj01-backups";
    fs::path                 destDir = tempDir.Path() / "Proj02";

    for( const char* dir : { "Proj01-backups", "sub/Other-backups", "Proj01-backups-notes" } )
    {
        fs::create_directories( srcDir / dir );
        std::ofstream( srcDir / dir / "file.zip" ) << "zip";
    }

    fs::create_directory( destDir );

    PROJECT_TREE_TRAVERSER traverser( nullptr, FromFsPath( srcDir ), wxS( "Proj01" ), FromFsPath( destDir ),
                                      wxS( "Proj02" ) );
    wxDir( FromFsPath( srcDir ) ).Traverse( traverser );

    BOOST_CHECK_EQUAL( traverser.GetErrors(), wxString() );
    BOOST_CHECK( !fs::exists( destDir / "Proj01-backups" ) );
    BOOST_CHECK( fs::exists( destDir / "sub" ) );
    BOOST_CHECK( !fs::exists( destDir / "sub" / "Other-backups" ) );
    BOOST_CHECK( fs::exists( destDir / "Proj01-backups-notes" / "file.zip" ) );
}


/**
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/17683
 *
 * A new project inside the old one must not be copied into itself, also when the two paths reach the
 * folder in different ways.
 */
BOOST_AUTO_TEST_CASE( SaveIntoSubfolder )
{
    for( bool viaSymlink : { false, true } )
    {
        BOOST_TEST_CONTEXT( "via symlink: " << viaSymlink )
        {
            KI_TEST::SCOPED_TEMP_DIR tempDir( wxS( "kicad-qa-tree-traverser" ) );
            fs::path                 realDir = tempDir.Path() / "Proj01";
            fs::path                 srcDir = realDir;
            fs::path                 destDir = realDir / "Proj02";

            fs::create_directories( realDir / "docs" );
            std::ofstream( realDir / "docs" / "notes.txt" ) << "notes";
            fs::create_directory( destDir );

            if( viaSymlink )
            {
                std::error_code ec;
                srcDir = tempDir.Path() / "link";
                fs::create_directory_symlink( realDir, srcDir, ec );

                // Windows needs a privilege for this
                if( ec )
                    continue;
            }

            PROJECT_TREE_TRAVERSER traverser( nullptr, FromFsPath( srcDir ), wxS( "Proj01" ), FromFsPath( destDir ),
                                              wxS( "Proj02" ) );
            wxDir( FromFsPath( srcDir ) ).Traverse( traverser );

            BOOST_CHECK_EQUAL( traverser.GetErrors(), wxString() );
            BOOST_CHECK( fs::exists( destDir / "docs" / "notes.txt" ) );
            BOOST_CHECK( !fs::exists( destDir / "Proj02" ) );

            // The old project has nothing new but the folder of the new one
            BOOST_CHECK_EQUAL( std::distance( fs::directory_iterator( realDir ), fs::directory_iterator() ), 2 );
        }
    }
}


BOOST_AUTO_TEST_SUITE_END()
