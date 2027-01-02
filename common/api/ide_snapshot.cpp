/*
 * This program source code file is part of KiCad, a free EDA CAD application.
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

#include <api/ide_snapshot.h>

#include <algorithm>

#include <wx/mstream.h>

#include <base_units.h>
#include <gal/cairo/cairo_print.h>
#include <gal/gal_display_options.h>
#include <gal/painter.h>
#include <render_settings.h>
#include <view/view.h>

static constexpr int DEFAULT_SIDE = 1400;

/// Claude's models scale down what has a longer side, those before 4.7 to this, the others to 2576: more would not
/// reach all of them, and costs up to three times the tokens
static constexpr int MAX_SIDE = 1568;


IDE_SNAPSHOT IDE_SNAPSHOT::Shrunk() const
{
    const int side = image.IsOk() ? std::max( image.GetWidth(), image.GetHeight() ) : 0;

    if( side <= MAX_SIDE )
        return *this;

    return { image.Scale( std::max( 1, image.GetWidth() * MAX_SIDE / side ),
                          std::max( 1, image.GetHeight() * MAX_SIDE / side ), wxIMAGE_QUALITY_BOX_AVERAGE ),
             area };
}


std::string IDE_SNAPSHOT::EncodePng() const
{
    wxMemoryOutputStream stream;

    if( !image.IsOk() || !image.SaveFile( stream, wxBITMAP_TYPE_PNG ) )
        return {};

    std::string png( stream.GetSize(), '\0' );
    stream.CopyTo( png.data(), png.size() );
    return png;
}


VECTOR2I IdeSnapshotSize( const BOX2I& aArea, VECTOR2I aSize )
{
    const double aspect = std::max<double>( aArea.GetWidth(), 1 ) / std::max<double>( aArea.GetHeight(), 1 );

    if( aSize.x <= 0 && aSize.y <= 0 )
        aSize = aspect >= 1 ? VECTOR2I( DEFAULT_SIDE, 0 ) : VECTOR2I( 0, DEFAULT_SIDE );

    if( aSize.x <= 0 )
        aSize.x = std::max( 1, KiROUND( aSize.y * aspect ) );
    else if( aSize.y <= 0 )
        aSize.y = std::max( 1, KiROUND( aSize.x / aspect ) );

    return aSize;
}


IDE_SNAPSHOT RenderIdeSnapshot( const KIGFX::VIEW& aView, const IDE_PAINTER_FACTORY& aPainterFactory,
                                const EDA_IU_SCALE& aIuScale, BOX2I aArea, const VECTOR2I& aSize )
{
    const double pixelsPerIu = std::min( (double) aSize.x / std::max<double>( aArea.GetWidth(), 1 ),
                                         (double) aSize.y / std::max<double>( aArea.GetHeight(), 1 ) );
    const VECTOR2I center = aArea.Centre();
    const VECTOR2I extent( KiROUND( aSize.x / pixelsPerIu ), KiROUND( aSize.y / pixelsPerIu ) );

    IDE_SNAPSHOT snapshot;
    snapshot.area = BOX2I( center - extent / 2, extent );
    snapshot.image = wxImage( aSize.x, aSize.y );
    snapshot.image.SetAlpha();

    {
        // What an item draws may depend on the zoom, so use the resolution of the canvas and zoom like it
        const double   dpi = aView.GetGAL()->GetScreenDPI();
        const double   iuPerInch = aIuScale.IU_PER_MM * 25.4;
        const double   zoom = pixelsPerIu * iuPerInch / dpi;
        const VECTOR2D sizeIn( aSize.x / dpi, aSize.y / dpi );

        KIGFX::GAL_DISPLAY_OPTIONS options;
        options.antialiasing_mode = KIGFX::GAL_ANTIALIASING_MODE::AA_HIGHQUALITY;

        std::unique_ptr<KIGFX::CAIRO_PRINT_GAL> gal =
                KIGFX::CAIRO_PRINT_GAL::Create( options, &snapshot.image, dpi );
        std::unique_ptr<KIGFX::PAINTER> painter = aPainterFactory( gal.get() );
        std::unique_ptr<KIGFX::VIEW>    view = aView.DataReference();

        view->SetGAL( gal.get() );
        view->SetPainter( painter.get() );
        view->UseDrawPriority( true );
        view->SetScaleLimits( 10e9, 0.0001 );

        // The cached drawings belong to the canvas
        for( int i = 0; i < KIGFX::VIEW::VIEW_MAX_LAYERS; ++i )
            view->SetLayerTarget( i, KIGFX::TARGET_NONCACHED );

        gal->SetWorldUnitLength( 1.0 / iuPerInch );
        gal->SetSheetSize( sizeIn );
        gal->SetNativePaperSize( sizeIn, gal->GetPrintCtx()->HasNativeLandscapeRotation() );
        view->SetMirror( aView.IsMirroredX(), false );
        view->SetScale( zoom );
        view->SetCenter( VECTOR2D( center ) );

        gal->SetClearColor( painter->GetSettings()->GetBackgroundColor() );
        gal->ClearScreen();

        KIGFX::GAL_DRAWING_CONTEXT context( gal.get() );
        view->Redraw();
    }

    snapshot.image.ClearAlpha();
    return snapshot;
}
