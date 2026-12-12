/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <svx/svdopath.hxx>

namespace sd
{
// Keep the clipped physical outline in Draw. Only the window needs the
// centerlines to antialias a stroke narrower than one display pixel.
struct OfdThinStroke final : SdrObjUserData
{
    basegfx::B2DPolyPolygon outline;
    basegfx::B2DPolyPolygon lines;
    basegfx::B2DRange clip;
    double width;

    OfdThinStroke(const SdrPathObj& path, const basegfx::B2DPolyPolygon& centerlines,
                  const basegfx::B2DRange& rect, double lineWidth)
        : SdrObjUserData(SdrInventor::Default, 0)
        , outline(path.GetPathPoly())
        , lines(centerlines)
        , clip(rect)
        , width(lineWidth)
    {
    }

    std::unique_ptr<SdrObjUserData> Clone(SdrObject*) const override
    {
        return std::make_unique<OfdThinStroke>(*this);
    }
};
}
