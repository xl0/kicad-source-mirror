# This program source code file is part of KiCad, a free EDA CAD application.
#
# Copyright The KiCad Developers, see AUTHORS.TXT for contributors.
#
# This program is free software; you can redistribute it and/or
# modify it under the terms of the GNU General Public License
# as published by the Free Software Foundation; either version 2
# of the License, or (at your option) any later version.

# Drives the project manager itself, so it needs xvfb-run and xdotool.  Skipped without them.
if( UNIX AND NOT APPLE )
    add_test(
        NAME qa_kicad_cancel_locked_project_e2e
        COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/cancel_locked_project_e2e.sh
                $<TARGET_FILE:kicad>
    )

    set_tests_properties( qa_kicad_cancel_locked_project_e2e PROPERTIES
        SKIP_RETURN_CODE 77
        TIMEOUT 300
    )

    setup_qa_env( qa_kicad_cancel_locked_project_e2e )
endif()
