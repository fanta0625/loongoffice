/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include <sdoffilter.hxx>
#include <drawdoc.hxx>
#include <DrawDocShell.hxx>
#include <sdpage.hxx>
#include <basegfx/polygon/b2dpolypolygon.hxx>
#include <basegfx/polygon/b2dpolypolygoncutter.hxx>
#include <basegfx/polygon/b2dpolygonclipper.hxx>
#include <basegfx/polygon/b2dlinegeometry.hxx>
#include <basegfx/polygon/b2dpolygontools.hxx>
#include <basegfx/polygon/b2dpolypolygontools.hxx>
#include <basegfx/matrix/b2dhommatrix.hxx>
#include <basegfx/utils/bgradient.hxx>
#include <basegfx/vector/b2enums.hxx>
#include <comphelper/scopeguard.hxx>
#include <comphelper/base64.hxx>
#include <osl/module.hxx>
#include <rtl/string.hxx>
#include <sal/log.hxx>
#include <sfx2/docfile.hxx>
#include <tools/stream.hxx>
#include <tools/json_writer.hxx>
#include <com/sun/star/beans/PropertyAttribute.hpp>
#include <com/sun/star/beans/XPropertyContainer.hpp>
#include <com/sun/star/document/XDocumentProperties.hpp>
#include <editeng/colritem.hxx>
#include <editeng/charscaleitem.hxx>
#include <editeng/eeitem.hxx>
#include <editeng/fhgtitem.hxx>
#include <editeng/fontitem.hxx>
#include <editeng/kernitem.hxx>
#include <editeng/outliner.hxx>
#include <editeng/outlobj.hxx>
#include <editeng/postitem.hxx>
#include <editeng/wghtitem.hxx>
#include <editeng/xmlcnitm.hxx>
#include <svx/svddef.hxx>
#include <svx/svdograf.hxx>
#include <svx/sdgcpitm.hxx>
#include <svx/annotation/Annotation.hxx>
#include <svx/svdogrp.hxx>
#include <svx/svdopath.hxx>
#include <svx/svdorect.hxx>
#include <svx/sdasitm.hxx>
#include <svx/sdtagitm.hxx>
#include <svx/sdtditm.hxx>
#include <svx/sdtfsitm.hxx>
#include <svx/xflclit.hxx>
#include <svx/xflbstit.hxx>
#include <svx/xflbmtit.hxx>
#include <svx/xbtmpit.hxx>
#include <svx/xflgrit.hxx>
#include <svx/xflftrit.hxx>
#include <svx/xfillit0.hxx>
#include <svx/xfltrit.hxx>
#include <svx/xlinjoit.hxx>
#include <svx/xlncapit.hxx>
#include <svx/xlnclit.hxx>
#include <svx/xlndsit.hxx>
#include <svx/xlineit0.hxx>
#include <svx/xlntrit.hxx>
#include <svx/xlnwtit.hxx>
#include <vcl/graphicfilter.hxx>
#include <vcl/embeddedfontsmanager.hxx>
#include <vcl/metric.hxx>
#include <vcl/svapp.hxx>
#include <vcl/virdev.hxx>
#include <sax/tools/converter.hxx>
#include <com/sun/star/beans/XPropertySet.hpp>
#include <com/sun/star/presentation/ClickAction.hpp>
#include <unotools/streamwrap.hxx>
#include <algorithm>
#include <cmath>
#include <map>
#include <vector>
#include <cstdint>
#include <memory>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>

namespace
{
struct ofd_document;
struct ofd_page;

enum
{
    DrawPath = 1, DrawSvg, DrawPng, DrawText, DrawBeginGroup, DrawEndGroup, DrawLink, DrawAnnotation,
    DrawFont, DrawBeginObject, DrawEndObject, DrawPictureFill, DrawPictureClip
};
enum { PathMove = 0, PathLine = 1, PathCurve = 2, PathClose = 3 };
enum { DrawFill = 1, DrawStroke = 2, DrawEvenOdd = 4, DrawBold = 8, DrawItalic = 16, DrawCustomMiter = 32 };
struct OfdDrawCommand
{
    int32_t Kind;
    double Points[6];
};
enum { DestinationXYZ = 1, DestinationRectangle, DestinationPage, DestinationWidth, DestinationHeight };
struct OfdDrawBox { double X, Y, Width, Height; };
struct OfdDrawStop { double Offset; uint32_t Argb; };
struct OfdDrawClip { const OfdDrawCommand* Commands; size_t Count; int32_t EvenOdd; };
struct OfdDrawObject
{
    uint32_t Kind, Flags;
    double X, Y, Width, Height;
    uint32_t Fill, Stroke;
    double StrokeWidth;
    int32_t Cap, Join;
    const OfdDrawCommand* Commands;
    size_t CommandCount;
    const void* Bytes;
    size_t Length;
    const char* Font;
    double FontSize, Baseline, Rotation;
    const double* TextAdvances;
    size_t TextAdvanceCount;
    double Dash, Gap;
    const OfdDrawStop* FillStops;
    size_t FillStopCount;
    int32_t FillAngle;
    int32_t TargetPage;
    const char* Author;
    const char* Modified;
    int32_t RectangularClip;
    OfdDrawBox Clip;
    const OfdDrawClip* Clips;
    size_t ClipCount;
    double CharScale;
    int32_t TransformedImage;
    struct { double Xx, Yx, Xy, Yy, X, Y; } ImageMatrix;
    const double* DashPattern;
    size_t DashCount;
    double DashPhase;
    int32_t RadialGradient;
    int32_t GradientCenterX, GradientCenterY;
    const char* AnnotationType;
    const char* AnnotationSubtype;
    double MiterLimit;
    OfdDrawBox ImageCrop;
    const char* SourceText;
    int32_t DestinationType, DestinationFlags;
    OfdDrawBox Destination;
    double DestinationZoom;
    int32_t ActionType;
    const void* ActionBytes;
    size_t ActionLength;
    const char* ActionExtension;
    const char* ActionOperator;
    int32_t ActionVolume, ActionRepeat;
    const char* BlendMode;
    const OfdDrawObject* BlendSource;
    const void* BlendBytes;
    size_t BlendLength;
    OfdDrawBox* ProjectedBounds;
};
using OfdDrawCallback = int32_t (*)(void*, const OfdDrawObject*);

void moduleAnchor() {}

const osl::Module& ofdModule()
{
    // GdkPixbuf registers types for the lifetime of the process. Keep its
    // loader resident across OFD documents.
    static osl::Module module;
    static const bool loaded = [] {
#if defined(_WIN32)
        constexpr auto library = "libloongofdedit.dll";
#else
        constexpr auto library = SAL_MODULENAME_WITH_VERSION("loongofdedit", "0");
#endif
        if (module.loadRelative(&moduleAnchor, library))
            return true;
        SAL_WARN("sd.ofd", "Unable to load " << library);
        return false;
    }();
    (void)loaded;
    return module;
}

class OfdEditSource
{
    ofd_document* mDocument = nullptr;
    void (*mClose)(ofd_document*) = nullptr;
    int32_t (*mLoadPage)(ofd_document*, int32_t, ofd_page**) = nullptr;
    void (*mClosePage)(ofd_page*) = nullptr;
    int32_t (*mVisit)(const ofd_page*, OfdDrawCallback, void*, uint32_t*) = nullptr;
    int32_t (*mVisitNavigation)(const ofd_document*, OfdDrawCallback, void*) = nullptr;

    template<typename Function> bool resolve(Function& function, const char* name)
    {
        function = reinterpret_cast<Function>(ofdModule().getFunctionSymbol(name));
        return function != nullptr;
    }

public:
    std::vector<Size> PageSizes;

    ~OfdEditSource()
    {
        if (mDocument)
            mClose(mDocument);
    }

    bool open(const OUString& path)
    {
        if (!ofdModule().is())
            return false;
        uint32_t (*version)() = nullptr;
        int32_t (*openFile)(const char*, ofd_document**) = nullptr;
        int32_t (*countPages)(const ofd_document*) = nullptr;
        int32_t (*pageSize)(const ofd_page*, double*, double*) = nullptr;
        if (!resolve(version, "lo_ofd_edit_abi_version") || version() != 2
            || !resolve(openFile, "lo_ofd_edit_open")
            || !resolve(mClose, "lo_ofd_edit_close")
            || !resolve(countPages, "lo_ofd_edit_page_count")
            || !resolve(mLoadPage, "lo_ofd_edit_load_page")
            || !resolve(mClosePage, "lo_ofd_edit_close_page")
            || !resolve(pageSize, "lo_ofd_edit_page_size")
            || !resolve(mVisit, "lo_ofd_edit_visit_page_v10")
            || !resolve(mVisitNavigation, "lo_ofd_edit_visit_navigation"))
            return false;
        if (auto status = openFile(OUStringToOString(path, RTL_TEXTENCODING_UTF8).getStr(), &mDocument))
        {
            SAL_WARN("sd.ofd", "Unable to open OFD for editing, status " << status);
            return false;
        }

        const auto count = countPages(mDocument);
        if (count < 1 || count > 16000)
            return false;
        PageSizes.reserve(count);
        for (int32_t index = 0; index < count; ++index)
        {
            ofd_page* page = nullptr;
            if (mLoadPage(mDocument, index, &page))
                return false;
            double width = 0;
            double height = 0;
            const auto status = pageSize(page, &width, &height);
            mClosePage(page);
            if (status || !std::isfinite(width) || !std::isfinite(height)
                || width <= 0 || height <= 0 || width > 100000 || height > 100000)
                return false;
            PageSizes.emplace_back(std::max(1L, std::lround(width * 100)),
                                   std::max(1L, std::lround(height * 100)));
        }
        return true;
    }

    bool visitNavigation(OfdDrawCallback callback, void* user)
    {
        return mVisitNavigation(mDocument, callback, user) == 0;
    }

    bool visitPage(int32_t index, OfdDrawCallback callback, void* user)
    {
        ofd_page* page = nullptr;
        if (mLoadPage(mDocument, index, &page))
            return false;
        comphelper::ScopeGuard close([&] { mClosePage(page); });
        uint32_t warnings = 0;
        const auto status = mVisit(page, callback, user, &warnings);
        if (warnings || status)
            SAL_WARN("sd.ofd", "OFD conversion page " << index + 1 << " status " << status
                                                       << " warnings " << warnings);
        return status == 0;
    }

};

tools::Long drawUnit(double mm) { return std::lround(mm * 100); }

Color drawColor(uint32_t argb) { return Color(ColorTransparency, argb & 0xffffff); }

sal_uInt16 drawTransparency(uint32_t argb)
{
    return ((255 - (argb >> 24)) * 100 + 127) / 255;
}

rtl::Reference<SdrObject> makeOfdPath(SdrModel& model, const OfdDrawObject& item,
                                    basegfx::B2DPolyPolygon geometry, bool fill, bool stroke)
{
    rtl::Reference<SdrObject> object = new SdrPathObj(
        model, fill ? SdrObjKind::PathFill : SdrObjKind::PathLine, std::move(geometry));
    object->SetMergedItem(XFillStyleItem(!fill ? css::drawing::FillStyle_NONE
        : item.FillStopCount ? css::drawing::FillStyle_GRADIENT : css::drawing::FillStyle_SOLID));
    object->SetMergedItem(XLineStyleItem(!stroke ? css::drawing::LineStyle_NONE
        : item.Dash > 0 ? css::drawing::LineStyle_DASH : css::drawing::LineStyle_SOLID));
    if (fill && item.FillStopCount)
    {
        basegfx::BColorStops stops;
        basegfx::BColorStops transparencyStops;
        const auto firstAlpha = item.FillStops[0].Argb >> 24;
        bool varyingAlpha = false;
        for (size_t i = 0; i < item.FillStopCount; ++i)
        {
            stops.emplace_back(item.FillStops[i].Offset, drawColor(item.FillStops[i].Argb).getBColor());
            const auto alpha = item.FillStops[i].Argb >> 24;
            const double transparency = 1 - alpha / 255.0;
            transparencyStops.emplace_back(item.FillStops[i].Offset,
                basegfx::BColor(transparency, transparency, transparency));
            varyingAlpha |= alpha != firstAlpha;
        }
        const auto kind = item.RadialGradient ? css::awt::GradientStyle_RADIAL
                                              : css::awt::GradientStyle_LINEAR;
        const basegfx::BGradient gradient(stops, kind, Degree10(item.FillAngle),
                                         item.GradientCenterX, item.GradientCenterY);
        object->SetMergedItem(XFillGradientItem(gradient));
        if (varyingAlpha)
            object->SetMergedItem(XFillFloatTransparenceItem(basegfx::BGradient(
                transparencyStops, kind, Degree10(item.FillAngle),
                item.GradientCenterX, item.GradientCenterY)));
        else
            object->SetMergedItem(XFillTransparenceItem(drawTransparency(item.FillStops[0].Argb)));
    }
    else if (fill)
    {
        object->SetMergedItem(XFillColorItem(OUString(), drawColor(item.Fill)));
        object->SetMergedItem(XFillTransparenceItem(drawTransparency(item.Fill)));
    }
    if (stroke)
    {
        object->SetMergedItem(XLineColorItem(OUString(), drawColor(item.Stroke)));
        object->SetMergedItem(XLineTransparenceItem(drawTransparency(item.Stroke)));
        object->SetMergedItem(XLineWidthItem(drawUnit(item.StrokeWidth)));
        if (item.Dash > 0)
            object->SetMergedItem(XLineDashItem(XDash(css::drawing::DashStyle_RECT, 0, 0,
                                                      1, item.Dash * 100, item.Gap * 100)));
        constexpr css::drawing::LineCap caps[] = { css::drawing::LineCap_BUTT,
                                                    css::drawing::LineCap_ROUND,
                                                    css::drawing::LineCap_SQUARE };
        constexpr css::drawing::LineJoint joins[] = { css::drawing::LineJoint_MITER,
                                                        css::drawing::LineJoint_ROUND,
                                                        css::drawing::LineJoint_BEVEL };
        if (item.Cap >= 0 && item.Cap < 3)
            object->SetMergedItem(XLineCapItem(caps[item.Cap]));
        if (item.Join >= 0 && item.Join < 3)
            object->SetMergedItem(XLineJointItem(joins[item.Join]));
    }
    return object;
}

basegfx::B2DPolyPolygon readOfdPath(const OfdDrawCommand* commands, size_t count)
{
    basegfx::B2DPolyPolygon geometry;
    basegfx::B2DPolygon contour;
    const auto finish = [&] {
        if (contour.count() > 1)
            geometry.append(contour);
        contour.clear();
    };
    for (size_t i = 0; i < count; ++i)
    {
        const auto& command = commands[i];
        const auto point = [&](size_t offset) {
            return basegfx::B2DPoint(command.Points[offset] * 100, command.Points[offset + 1] * 100);
        };
        switch (command.Kind)
        {
            case PathMove: finish(); contour.append(point(0)); break;
            case PathLine: contour.append(point(0)); break;
            case PathCurve: contour.appendBezierSegment(point(0), point(2), point(4)); break;
            case PathClose: contour.setClosed(true); finish(); break;
            default: return {};
        }
    }
    finish();
    return geometry;
}

basegfx::B2DPolyPolygon cutOfdDashes(const basegfx::B2DPolyPolygon& geometry,
                                    const OfdDrawObject& item)
{
    std::vector<double> pattern(item.DashPattern, item.DashPattern + item.DashCount);
    if (pattern.size() % 2)
        pattern.insert(pattern.end(), item.DashPattern, item.DashPattern + item.DashCount);
    for (auto& value : pattern)
        value *= 100;
    const double period = std::accumulate(pattern.begin(), pattern.end(), 0.0);
    double phase = std::fmod(item.DashPhase * 100, period);
    if (phase < 0)
        phase += period;
    size_t first = 0;
    while (phase >= pattern[first])
    {
        phase -= pattern[first];
        first = (first + 1) % pattern.size();
    }
    basegfx::B2DPolyPolygon result;
    for (sal_uInt32 index = 0; index < geometry.count(); ++index)
    {
        const auto& contour = geometry.getB2DPolygon(index);
        const double length = basegfx::utils::getLength(contour);
        size_t part = first;
        double start = 0;
        double end = pattern[part] - phase;
        basegfx::B2DPolygon firstDash;
        while (start < length)
        {
            if (part % 2 == 0)
            {
                auto segment = basegfx::utils::getSnippetAbsolute(contour, start,
                                                                 std::min(end, length), length);
                if (segment.count() > 1)
                {
                    if (contour.isClosed() && start == 0 && end < length)
                        firstDash = std::move(segment);
                    else
                    {
                        // A dash crossing the closing point has a join there,
                        // with caps only at the two visible ends.
                        if (end >= length && firstDash.count())
                        {
                            segment.setNextControlPoint(segment.count() - 1,
                                                        firstDash.getNextControlPoint(0));
                            segment.append(firstDash, 1);
                            firstDash.clear();
                        }
                        result.append(segment);
                    }
                }
            }
            start = end;
            part = (part + 1) % pattern.size();
            end += pattern[part];
        }
        if (firstDash.count())
            result.append(firstDash);
    }
    return result;
}

std::vector<OfdDrawStop> rebaseOfdGradient(const OfdDrawObject& item,
                                                  const basegfx::B2DRange& original,
                                                  const basegfx::B2DRange& clipped)
{
    const bool horizontal = item.FillAngle == 900 || item.FillAngle == 2700;
    const bool reverse = item.FillAngle == 1800 || item.FillAngle == 2700;
    const auto offset = [&](double position) {
        const double origin = horizontal ? original.getMinX() : original.getMinY();
        const double size = horizontal ? original.getWidth() : original.getHeight();
        const double value = (position - origin) / size;
        return std::clamp(reverse ? 1 - value : value, 0.0, 1.0);
    };
    const double first = item.RadialGradient
        ? std::clamp(1 - std::hypot(clipped.getWidth(), clipped.getHeight())
                         / std::hypot(original.getWidth(), original.getHeight()), 0.0, 1.0)
        : offset(horizontal ? (reverse ? clipped.getMaxX() : clipped.getMinX())
                            : (reverse ? clipped.getMaxY() : clipped.getMinY()));
    const double last = item.RadialGradient ? 1.0
        : offset(horizontal ? (reverse ? clipped.getMinX() : clipped.getMaxX())
                            : (reverse ? clipped.getMinY() : clipped.getMaxY()));
    const auto* begin = item.FillStops;
    const auto* end = begin + item.FillStopCount;
    const auto sample = [&](double t, bool fromRight) {
        const auto compare = [](const OfdDrawStop& stop, double position) {
            return stop.Offset < position;
        };
        const auto* next = std::lower_bound(begin, end, t, compare);
        if (next != end && next->Offset == t)
        {
            if (fromRight)
                while (next + 1 != end && next[1].Offset == t)
                    ++next;
            return next->Argb;
        }
        if (next == begin || next == end)
            return (next == begin ? begin : end - 1)->Argb;
        const auto& previous = next[-1];
        const double weight = (t - previous.Offset) / (next->Offset - previous.Offset);
        uint32_t color = 0;
        for (unsigned shift = 0; shift < 32; shift += 8)
        {
            const auto a = (previous.Argb >> shift) & 0xff;
            const auto b = (next->Argb >> shift) & 0xff;
            color |= static_cast<uint32_t>(std::lround(std::lerp(double(a), double(b), weight))) << shift;
        }
        return color;
    };

    std::vector<OfdDrawStop> stops{{0, sample(first, true)}};
    for (auto* stop = begin; stop != end; ++stop)
        if (stop->Offset > first && stop->Offset < last)
            stops.push_back({(stop->Offset - first) / (last - first), stop->Argb});
    stops.push_back({1, sample(last, false)});
    return stops;
}

bool importOfdPath(SdrModel& model, SdrObjList& destination, const OfdDrawObject& item)
{
    auto geometry = readOfdPath(item.Commands, item.CommandCount);
    const bool fill = item.Flags & DrawFill;
    const bool stroke = item.Flags & DrawStroke;
    if (!geometry.count())
        return false;
    const bool normalizeFill = fill && !(item.Flags & DrawEvenOdd);
    const bool expandStroke = item.RectangularClip || (item.Flags & DrawCustomMiter);
    if (item.DashCount && !expandStroke)
    {
        auto dashes = cutOfdDashes(geometry, item);
        if (fill)
        {
            auto area = normalizeFill ? basegfx::utils::createNonzeroConform(geometry) : geometry;
            if (area.count())
                destination.NbcInsertObject(makeOfdPath(model, item, std::move(area), true, false).get());
        }
        for (sal_uInt32 index = 0; index < dashes.count(); ++index)
            destination.NbcInsertObject(makeOfdPath(model, item,
                basegfx::B2DPolyPolygon(dashes.getB2DPolygon(index)), false, true).get());
        return true;
    }
    if (expandStroke)
    {
        const auto& clip = item.Clip;
        const basegfx::B2DRange range(clip.X * 100, clip.Y * 100,
            (clip.X + clip.Width) * 100, (clip.Y + clip.Height) * 100);
        std::vector<basegfx::B2DPolyPolygon> clipPaths;
        for (size_t i = 0; i < item.ClipCount; ++i)
        {
            const auto& outline = item.Clips[i];
            auto clippingPath = readOfdPath(outline.Commands, outline.Count);
            clippingPath.setClosed(true);
            if (!outline.EvenOdd)
                clippingPath = basegfx::utils::createNonzeroConform(clippingPath);
            clipPaths.push_back(std::move(clippingPath));
        }
        const auto clipArea = [&](basegfx::B2DPolyPolygon area) {
            if (item.RectangularClip)
                area = basegfx::utils::clipPolyPolygonOnRange(area, range, true, false);
            for (const auto& clippingPath : clipPaths)
            {
                if (!area.count() || !clippingPath.count())
                    return basegfx::B2DPolyPolygon{};
                area = basegfx::utils::clipPolyPolygonOnPolyPolygon(area, clippingPath, true, false);
            }
            return area;
        };
        rtl::Reference<SdrObject> fillObject, strokeObject;
        if (fill)
        {
            auto area = geometry;
            area.setClosed(true);
            if (normalizeFill)
                area = basegfx::utils::createNonzeroConform(area);
            area = clipArea(std::move(area));
            if (area.count())
            {
                auto style = item;
                std::vector<OfdDrawStop> stops;
                if (item.FillStopCount && item.RectangularClip)
                {
                    stops = rebaseOfdGradient(item, geometry.getB2DRange(), area.getB2DRange());
                    style.FillStops = stops.data();
                    style.FillStopCount = stops.size();
                }
                fillObject = makeOfdPath(model, style, std::move(area), true, false);
            }
        }
        if (stroke)
        {
            constexpr basegfx::B2DLineJoin joins[] = {basegfx::B2DLineJoin::Miter,
                basegfx::B2DLineJoin::Round, basegfx::B2DLineJoin::Bevel};
            constexpr css::drawing::LineCap caps[] = {css::drawing::LineCap_BUTT,
                css::drawing::LineCap_ROUND, css::drawing::LineCap_SQUARE};
            const auto centerlines = item.DashCount ? cutOfdDashes(geometry, item) : geometry;
            const double miterAngle = 2 * std::asin(1 / std::max(1.0, item.MiterLimit));
            basegfx::B2DPolyPolygonVector outlines;
            for (sal_uInt32 index = 0; index < centerlines.count(); ++index)
            {
                const auto pieces = basegfx::utils::createAreaGeometry(
                    centerlines.getB2DPolygon(index), item.StrokeWidth * 50,
                    joins[std::clamp(item.Join, 0, 2)], caps[std::clamp(item.Cap, 0, 2)],
                    basegfx::deg2rad(12.5), 0.4, miterAngle);
                // The edge, cap and join polygons can overlap and must be unioned.
                for (sal_uInt32 piece = 0; piece < pieces.count(); ++piece)
                    outlines.emplace_back(pieces.getB2DPolygon(piece));
            }
            auto area = clipArea(basegfx::utils::mergeToSinglePolyPolygon(outlines));
            if (area.count())
            {
                auto style = item;
                style.Fill = item.Stroke;
                style.FillStopCount = 0;
                strokeObject = makeOfdPath(model, style, std::move(area), true, false);
            }
        }
        if (fillObject && strokeObject)
        {
            rtl::Reference<SdrObjGroup> group = new SdrObjGroup(model);
            group->GetSubList()->NbcInsertObject(fillObject.get());
            group->GetSubList()->NbcInsertObject(strokeObject.get());
            destination.NbcInsertObject(group.get());
        }
        else if (fillObject || strokeObject)
            destination.NbcInsertObject(fillObject ? fillObject.get() : strokeObject.get());
        return true;
    }
    // A stroke-only outline can contain several independently drawn contours.
    // Filled paths and translucent strokes need to keep their shared geometry.
    if (!fill && stroke && (item.Stroke >> 24) == 255 && geometry.count() > 1
        && geometry.isClosed())
    {
        for (sal_uInt32 index = 0; index < geometry.count(); ++index)
        {
            auto object = makeOfdPath(model, item,
                                      basegfx::B2DPolyPolygon(geometry.getB2DPolygon(index)),
                                      false, true);
            destination.NbcInsertObject(object.get());
        }
        return true;
    }
    rtl::Reference<SdrObject> object;
    if (normalizeFill)
    {
        auto normalized = basegfx::utils::createNonzeroConform(geometry);
        if (!stroke)
            object = makeOfdPath(model, item, std::move(normalized), true, false);
        else if (normalized != geometry)
        {
            rtl::Reference<SdrObjGroup> group = new SdrObjGroup(model);
            if (normalized.count())
                group->GetSubList()->NbcInsertObject(
                    makeOfdPath(model, item, std::move(normalized), true, false).get());
            group->GetSubList()->NbcInsertObject(
                makeOfdPath(model, item, std::move(geometry), false, true).get());
            object = std::move(group);
        }
    }
    if (!object)
        object = makeOfdPath(model, item, std::move(geometry), fill, stroke);
    destination.NbcInsertObject(object.get());
    return true;
}

vcl::Font ofdTextFont(const OfdDrawObject& item)
{
    vcl::Font font(OUString::fromUtf8(item.Font), Size(0, drawUnit(item.FontSize)));
    font.SetWeight(item.Flags & DrawBold ? WEIGHT_BOLD : WEIGHT_NORMAL);
    font.SetItalic(item.Flags & DrawItalic ? ITALIC_NORMAL : ITALIC_NONE);
    return font;
}

rtl::Reference<SdrObject> importOfdText(SdrModel& model, const OfdDrawObject& item)
{
    const auto font = ofdTextFont(item);
    const OUString& family = font.GetFamilyName();
    const OUString text = OUString::fromUtf8(
        std::string_view(static_cast<const char*>(item.Bytes), item.Length));
    const auto size = font.GetFontSize().Height();
    const auto weight = font.GetWeight();
    const auto posture = font.GetItalic();
    ScopedVclPtrInstance<VirtualDevice> device;
    device->SetMapMode(MapMode(MapUnit::Map100thMM));
    device->SetFont(font);
    const auto metric = device->GetFontMetric();
    const auto charScale = static_cast<sal_uInt16>(std::lround(item.CharScale * 100));
    const double widthScale = charScale / 100.0;
    auto width = std::lround(device->GetTextWidth(text) * widthScale);
    KernArray advances;
    if (item.TextAdvanceCount)
    {
        advances.resize(text.getLength());
        device->GetTextArray(text, &advances);
        double laidOutWidth = (advances.back() - advances[text.getLength() - 2]) * widthScale;
        for (size_t i = 0; i < item.TextAdvanceCount; ++i)
            laidOutWidth += item.TextAdvances[i] * 100;
        width = std::max(width, std::lround(laidOutWidth));
    }
    const tools::Rectangle bounds(
        Point(drawUnit(item.X), drawUnit(item.Baseline) - metric.GetAscent()),
        Size(width + (text.getLength() > 1 ? size : 3), metric.GetLineHeight()));
    rtl::Reference<SdrRectObj> object = new SdrRectObj(model, bounds, SdrObjKind::Text);
    object->SetMergedItem(XFillStyleItem(css::drawing::FillStyle_NONE));
    object->SetMergedItem(XLineStyleItem(css::drawing::LineStyle_NONE));
    object->SetMergedItem(makeSdrTextUpperDistItem(0));
    object->SetMergedItem(makeSdrTextLowerDistItem(0));
    object->SetMergedItem(makeSdrTextRightDistItem(0));
    object->SetMergedItem(makeSdrTextLeftDistItem(0));
    object->SetMergedItem(makeSdrTextAutoGrowHeightItem(false));
    object->SetMergedItem(makeSdrTextAutoGrowWidthItem(false));
    object->SetMergedItem(makeSdrTextWordWrapItem(false));
    object->NbcSetText(text);
    auto attributes = SfxItemSet::makeFixedSfxItemSet<EE_ITEMS_START, EE_ITEMS_END>(
        *object->GetMergedItemSet().GetPool());
    attributes.Put(SvxFontItem(FAMILY_DONTKNOW, family, OUString(), PITCH_DONTKNOW,
                               RTL_TEXTENCODING_UNICODE, EE_CHAR_FONTINFO));
    attributes.Put(SvxFontItem(FAMILY_DONTKNOW, family, OUString(), PITCH_DONTKNOW,
                               RTL_TEXTENCODING_UNICODE, EE_CHAR_FONTINFO_CJK));
    attributes.Put(SvxFontItem(FAMILY_DONTKNOW, family, OUString(), PITCH_DONTKNOW,
                               RTL_TEXTENCODING_UNICODE, EE_CHAR_FONTINFO_CTL));
    attributes.Put(SvxFontHeightItem(size, 100, EE_CHAR_FONTHEIGHT));
    attributes.Put(SvxFontHeightItem(size, 100, EE_CHAR_FONTHEIGHT_CJK));
    attributes.Put(SvxFontHeightItem(size, 100, EE_CHAR_FONTHEIGHT_CTL));
    attributes.Put(SvxWeightItem(weight, EE_CHAR_WEIGHT));
    attributes.Put(SvxWeightItem(weight, EE_CHAR_WEIGHT_CJK));
    attributes.Put(SvxWeightItem(weight, EE_CHAR_WEIGHT_CTL));
    attributes.Put(SvxPostureItem(posture, EE_CHAR_ITALIC));
    attributes.Put(SvxPostureItem(posture, EE_CHAR_ITALIC_CJK));
    attributes.Put(SvxPostureItem(posture, EE_CHAR_ITALIC_CTL));
    attributes.Put(SvxColorItem(drawColor(item.Fill), EE_CHAR_COLOR));
    if (charScale != 100)
        attributes.Put(SvxCharScaleWidthItem(charScale, EE_CHAR_FONTWIDTH));
    object->SetMergedItemSet(attributes);
    object->SetMergedItem(SdrTextHorzAdjustItem(SDRTEXTHORZADJUST_LEFT));
    if (item.TextAdvanceCount)
    {
        Outliner outliner(attributes.GetPool(), OutlinerMode::TextObject);
        outliner.SetText(*object->GetOutlinerParaObject());
        auto tracking = SfxItemSet::makeFixedSfxItemSet<EE_CHAR_KERNING, EE_CHAR_KERNING>(
            *attributes.GetPool());
        for (size_t i = 0; i < item.TextAdvanceCount; ++i)
        {
            const auto natural = (advances[i] - (i ? advances[i - 1] : 0.0)) * widthScale;
            const auto extra = std::clamp(std::lround(item.TextAdvances[i] * 100 - natural),
                                          -32768L, 32767L);
            if (extra)
            {
                tracking.Put(SvxKerningItem(extra, EE_CHAR_KERNING));
                outliner.QuickSetAttribs(tracking, ESelection(0, i, 0, i + 1));
            }
        }
        object->NbcSetOutlinerParaObject(outliner.CreateParaObject(), false);
    }
    object->SetSnapRect(bounds);
    if (item.Rotation)
        object->SdrAttrObj::NbcRotate(Point(drawUnit(item.X), drawUnit(item.Baseline)),
                                     Degree100(std::lround(item.Rotation * 100)));
    return object;
}

rtl::Reference<SdrObject> tryOfdShapedText(SdrModel& model, const OfdDrawObject& item)
{
    if (!item.SourceText || !item.Font || !item.FontSize || (item.Fill >> 24) != 255
        || item.RectangularClip)
        return {};
    const OUString text = OUString::fromUtf8(item.SourceText);
    ScopedVclPtrInstance<VirtualDevice> device;
    device->SetMapMode(MapMode(MapUnit::Map100thMM));
    auto font = ofdTextFont(item);
    font.SetAlignment(ALIGN_BASELINE);
    device->SetFont(font);
    basegfx::B2DPolyPolygonVector glyphs;
    if (!device->GetTextOutlines(glyphs, text, 0))
        return {};
    basegfx::B2DPolyPolygon shaped;
    for (const auto& glyph : glyphs)
        shaped.append(glyph);
    if (!shaped.count())
        return {};
    auto original = readOfdPath(item.Commands, item.CommandCount);
    if (!original.count() || original.count() > 256)
        return {};
    const auto originalBounds = original.getB2DRange();
    const auto shapedBounds = shaped.getB2DRange();
    if (shapedBounds.getWidth() <= 0)
        return {};
    const auto scaling = std::lround(originalBounds.getWidth() / shapedBounds.getWidth() * 100);
    const double baseline = originalBounds.getMinY() - shapedBounds.getMinY();
    if (scaling < 95 || scaling > 105 || std::abs(baseline - item.Baseline * 100) > 30)
        return {};
    const double sx = scaling / 100.0;
    const double x = originalBounds.getMinX() - shapedBounds.getMinX() * sx;
    basegfx::B2DHomMatrix placement;
    placement.scale(sx, 1);
    placement.translate(x, baseline);
    shaped.transform(placement);
    auto source = basegfx::utils::prepareForPolygonOperation(original);
    auto target = basegfx::utils::prepareForPolygonOperation(shaped);
    const auto area = std::abs(basegfx::utils::getSignedArea(source));
    const auto different = basegfx::utils::solvePolygonOperationXor(source, target);
    if (area <= 0 || std::abs(basegfx::utils::getSignedArea(different)) > area * .025)
        return {};
    auto converted = item;
    converted.X = x / 100;
    converted.CharScale = sx;
    converted.Baseline = baseline / 100;
    converted.Bytes = item.SourceText;
    converted.Length = std::char_traits<char>::length(item.SourceText);
    return importOfdText(model, converted);
}

struct OfdPageMetadata
{
    struct Action
    {
        int32_t Type;
        OUString Extension, Operator, Resource;
        int32_t Volume;
        bool Repeat;
    };
    struct Link
    {
        tools::Rectangle Bounds;
        OUString Uri;
        int32_t Target;
        rtl::Reference<SdrObject> Object;
        int32_t DestinationType, DestinationFlags;
        OfdDrawBox Destination;
        double Zoom;
        std::optional<Action> EmbeddedAction;
    };
    struct Comment
    {
        OfdDrawBox Bounds;
        OUString Text, Author, Modified, Type, Subtype;
    };
    std::vector<Link> Links;
    std::vector<Comment> Comments;
};

struct OfdPageImport
{
    SdrPage& Page;
    OfdPageMetadata& Metadata;
    SfxMedium& Medium;
    std::map<OUString, OUString>& ActionResources;
    struct ObjectScope
    {
        SdrObjList& Destination;
        size_t Start;
        std::optional<size_t> Link;
        std::optional<size_t> Comment;
        std::vector<rtl::Reference<SdrObject>> Hotspots;
    };
    struct TextRun
    {
        OfdDrawObject Item;
        std::string Text, Font;
        std::vector<double> Advances;
        // Position of the last glyph and its natural width, in millimetres.
        double LastOrigin;
        double LastWidth;
        bool ApplyAdvances;
    };

    std::vector<rtl::Reference<SdrObjGroup>> Groups;
    std::vector<ObjectScope> Objects;
    std::optional<TextRun> PendingText;
    basegfx::B2DPolyPolygon PictureClip;

    SdrObjList& destination() const
    {
        return Groups.empty() ? static_cast<SdrObjList&>(Page) : *Groups.back()->GetSubList();
    }

    void flushText();
    void appendText(const OfdDrawObject&);
    bool finishObject();
};

void OfdPageImport::flushText()
{
    if (!PendingText)
        return;
    auto& run = *PendingText;
    run.Item.Bytes = run.Text.data();
    run.Item.Length = run.Text.size();
    run.Item.Font = run.Font.c_str();
    run.Item.TextAdvances = run.Advances.data();
    run.Item.TextAdvanceCount = run.ApplyAdvances ? run.Advances.size() : 0;
    auto object = importOfdText(Page.getSdrModelFromSdrPage(), run.Item);
    destination().NbcInsertObject(object.get());
    PendingText.reset();
}

void OfdPageImport::appendText(const OfdDrawObject& item)
{
    const std::string_view utf8(static_cast<const char*>(item.Bytes), item.Length);
    const auto text = OUString::fromUtf8(utf8);
    if (text.isEmpty())
        return;
    if (item.Rotation || std::any_of(text.getStr(), text.getStr() + text.getLength(),
                                    [](sal_Unicode ch) {
                                        return (ch >= 0xd800 && ch <= 0xdfff)
                                            || (ch >= 0x0590 && ch <= 0x097f);
                                    }))
    {
        flushText();
        auto object = importOfdText(Page.getSdrModelFromSdrPage(), item);
        destination().NbcInsertObject(object.get());
        return;
    }

    ScopedVclPtrInstance<VirtualDevice> device;
    device->SetMapMode(MapMode(MapUnit::Map100thMM));
    device->SetFont(ofdTextFont(item));
    KernArray measured;
    device->GetTextArray(text, &measured);
    const double scale = std::lround(item.CharScale * 100) / 10000.0;
    std::vector<double> advances;
    advances.reserve(text.getLength() - 1);
    for (sal_Int32 i = 0; i + 1 < text.getLength(); ++i)
    {
        const double natural = (measured[i] - (i ? measured[i - 1] : 0.0)) * scale;
        advances.push_back(size_t(i) < item.TextAdvanceCount ? item.TextAdvances[i] : natural);
    }
    const auto lastOrigin = item.X + std::accumulate(advances.begin(), advances.end(), 0.0);
    const auto lastWidth = (measured.back() - (text.getLength() > 1
        ? measured[text.getLength() - 2] : 0.0)) * scale;
    if (PendingText)
    {
        auto& run = *PendingText;
        const double gap = item.X - run.LastOrigin - run.LastWidth;
        // Keep ligatures from forming across separate OFD runs.
        const bool ligature = (run.Text.back() == 'f'
            && (utf8.front() == 'i' || utf8.front() == 'l' || utf8.front() == 'f'));
        if (run.Item.Baseline == item.Baseline && run.Item.Flags == item.Flags
            && run.Item.Fill == item.Fill && run.Item.FontSize == item.FontSize
            && run.Item.CharScale == item.CharScale && run.Font == item.Font
            && item.X > run.LastOrigin && gap >= -item.FontSize * 0.12
            && gap <= item.FontSize * 0.18 && !ligature && run.Text.size() + utf8.size() <= 4096)
        {
            run.Advances.push_back(item.X - run.LastOrigin);
            run.Advances.insert(run.Advances.end(), advances.begin(), advances.end());
            run.Text.append(utf8);
            run.LastOrigin = lastOrigin;
            run.LastWidth = lastWidth;
            run.ApplyAdvances = true;
            return;
        }
        flushText();
    }
    // For a standalone run, let Draw keep its natural advances unless OFD positions the glyphs.
    PendingText.emplace(TextRun{item, std::string(utf8), item.Font, std::move(advances),
                                lastOrigin, lastWidth, item.TextAdvanceCount != 0});
}

bool OfdPageImport::finishObject()
{
    if (Objects.empty() || &Objects.back().Destination != &destination())
        return false;
    auto scope = std::move(Objects.back());
    Objects.pop_back();
    auto& list = scope.Destination;
    for (const auto& hotspot : scope.Hotspots)
        list.NbcInsertObject(list.NbcRemoveObject(hotspot->GetOrdNum()).get());
    const auto count = list.GetObjCount() - scope.Start;
    if ((!scope.Link && !scope.Comment && scope.Hotspots.empty()) || !count)
        return true;

    rtl::Reference<SdrObject> object = list.GetObj(scope.Start);
    if (count > 1)
    {
        rtl::Reference<SdrObjGroup> group = new SdrObjGroup(Page.getSdrModelFromSdrPage());
        for (size_t i = 0; i < count; ++i)
        {
            auto child = list.NbcRemoveObject(scope.Start);
            group->GetSubList()->NbcInsertObject(child.get());
        }
        list.NbcInsertObject(group.get(), scope.Start);
        object = group;
    }
    if (scope.Comment)
    {
        const auto& comment = Metadata.Comments[*scope.Comment];
        if (!comment.Type.isEmpty() || !comment.Subtype.isEmpty())
        {
            const auto title = comment.Type.isEmpty() ? comment.Subtype
                : comment.Subtype.isEmpty() ? comment.Type : comment.Type + u" / "_ustr + comment.Subtype;
            object->SetTitle(title);
        }
    }
    if (scope.Link)
        Metadata.Links[*scope.Link].Object = object;
    return true;
}

bool activateOfdFont(OfdPageImport& import, const OfdDrawObject& item)
{
    auto& document = static_cast<SdDrawDocument&>(import.Page.getSdrModelFromSdrPage());
    const OUString name = OUString::fromUtf8(item.Font);
    if (!document.GetDocSh() || name.isEmpty() || !item.Length)
        return false;
    auto* device = Application::GetDefaultDevice();
    if (device->IsFontAvailable(name))
    {
        const auto url = EmbeddedFontsManager::fontFileUrl(name, FAMILY_DONTKNOW, ITALIC_NONE,
            item.Flags & DrawBold ? WEIGHT_BOLD : WEIGHT_NORMAL, PITCH_DONTKNOW,
            EmbeddedFontsManager::FontRights::EditingAllowed);
        if (url.isEmpty())
            return false;
        SvFileStream font(url, StreamMode::READ);
        if (font.TellEnd() != item.Length)
            return false;
        std::vector<unsigned char> installed(item.Length);
        if (font.ReadBytes(installed.data(), installed.size()) != installed.size()
            || !std::equal(installed.begin(), installed.end(),
                           static_cast<const unsigned char*>(item.Bytes)))
            return false;
    }
    else
    {
        auto stream = std::make_unique<SvMemoryStream>(const_cast<void*>(item.Bytes), item.Length,
                                                       StreamMode::READ);
        {
            EmbeddedFontsManager manager(document.GetDocSh()->GetModel());
            if (!manager.addEmbeddedFont(new utl::OInputStreamWrapper(std::move(stream)), name,
                                         u"?", {}))
                return false;
        }
        import.Medium.activateEmbeddedFonts();
        if (!device->IsFontAvailable(name))
            return false;
    }
    document.SetEmbedFonts(true);
    document.SetEmbedUsedFontsOnly(true);
    return true;
}

tools::Rectangle ofdObjectBounds(const OfdDrawObject& item)
{
    return tools::Rectangle(Point(drawUnit(item.X), drawUnit(item.Y)),
                            Size(drawUnit(item.Width), drawUnit(item.Height)));
}

int32_t importOfdObject(void* target, const OfdDrawObject* item)
{
    auto& import = *static_cast<OfdPageImport*>(target);
    auto& model = import.Page.getSdrModelFromSdrPage();
    try
    {
        if (item->Kind == DrawText)
        {
            import.appendText(*item);
            return 0;
        }
        import.flushText();
        if (item->Kind == DrawBeginObject)
        {
            auto& destination = import.destination();
            import.Objects.push_back({destination, destination.GetObjCount(), {}, {}, {}});
            return 0;
        }
        if (item->Kind == DrawEndObject)
            return import.finishObject() ? 0 : 1;
        if (item->Kind == DrawFont)
            return activateOfdFont(import, *item) ? 0 : 1;
        if (item->Kind == DrawLink || item->Kind == DrawAnnotation)
        {
            const OUString text = OUString::fromUtf8(
                std::string_view(static_cast<const char*>(item->Bytes), item->Length));
            if (item->Kind == DrawLink)
            {
                rtl::Reference<SdrObject> hotspot;
                if (item->CommandCount)
                {
                    auto area = readOfdPath(item->Commands, item->CommandCount);
                    if (!area.count())
                        return 0;
                    auto style = *item;
                    style.Fill = 0;
                    hotspot = makeOfdPath(model, style, std::move(area), true, false);
                    import.destination().NbcInsertObject(hotspot.get());
                    if (item->Flags && !import.Objects.empty())
                        import.Objects.back().Hotspots.push_back(hotspot);
                }
                else if (item->Flags && !import.Objects.empty() && !import.Objects.back().Link)
                    import.Objects.back().Link = import.Metadata.Links.size();
                std::optional<OfdPageMetadata::Action> action;
                if (item->ActionType && item->ActionLength)
                {
                    auto [entry, inserted] = import.ActionResources.try_emplace(text);
                    if (inserted)
                    {
                        css::uno::Sequence<sal_Int8> bytes(
                            static_cast<const sal_Int8*>(item->ActionBytes), item->ActionLength);
                        OUStringBuffer data;
                        comphelper::Base64::encode(data, bytes);
                        entry->second = data.makeStringAndClear();
                    }
                    action.emplace(OfdPageMetadata::Action{item->ActionType,
                        OUString::fromUtf8(item->ActionExtension),
                        OUString::fromUtf8(item->ActionOperator), text,
                        item->ActionVolume, bool(item->ActionRepeat)});
                }
                import.Metadata.Links.push_back({ofdObjectBounds(*item), text, item->TargetPage, hotspot,
                    item->DestinationType, item->DestinationFlags, item->Destination,
                    item->DestinationZoom, std::move(action)});
            }
            else
            {
                if (!import.Objects.empty())
                    import.Objects.back().Comment = import.Metadata.Comments.size();
                import.Metadata.Comments.push_back({{item->X, item->Y, item->Width, item->Height},
                    text, OUString::fromUtf8(item->Author), OUString::fromUtf8(item->Modified),
                    OUString::fromUtf8(item->AnnotationType), OUString::fromUtf8(item->AnnotationSubtype)});
            }
            return 0;
        }
        if (item->Kind == DrawBeginGroup)
        {
            import.Groups.emplace_back(new SdrObjGroup(model));
            return 0;
        }
        if (item->Kind == DrawEndGroup)
        {
            if (import.Groups.empty())
                return 1;
            auto group = std::move(import.Groups.back());
            import.Groups.pop_back();
            if (group->GetSubList()->GetObjCount())
                import.destination().NbcInsertObject(group.get());
            return 0;
        }
        rtl::Reference<SdrObject> object;
        if (item->Kind == DrawPictureClip)
        {
            const auto& bounds = item->Clip;
            const basegfx::B2DRange range(bounds.X * 100, bounds.Y * 100,
                (bounds.X + bounds.Width) * 100, (bounds.Y + bounds.Height) * 100);
            auto geometry = basegfx::B2DPolyPolygon(basegfx::utils::createPolygonFromRect(range));
            for (size_t i = 0; i < item->ClipCount && geometry.count(); ++i)
            {
                const auto& clip = item->Clips[i];
                auto area = readOfdPath(clip.Commands, clip.Count);
                area.setClosed(true);
                if (!clip.EvenOdd)
                    area = basegfx::utils::createNonzeroConform(area);
                if (!i && range.isInside(area.getB2DRange()))
                    geometry = std::move(area);
                else
                    geometry = basegfx::utils::clipPolyPolygonOnPolyPolygon(
                        geometry, area, true, false);
            }
            import.PictureClip = std::move(geometry);
            const auto result = import.PictureClip.getB2DRange();
            if (!result.isEmpty())
                *item->ProjectedBounds = {result.getMinX() / 100, result.getMinY() / 100,
                    result.getWidth() / 100, result.getHeight() / 100};
            return 0;
        }
        if (item->Kind == DrawPath)
        {
            auto& destination = import.destination();
            if (auto text = tryOfdShapedText(model, *item))
            {
                destination.NbcInsertObject(text.get());
                return 0;
            }
            const auto first = destination.GetObjCount();
            if (!importOfdPath(model, destination, *item))
                return 1;
            if (item->SourceText && *item->SourceText && first < destination.GetObjCount())
                destination.GetObj(first)->SetDescription(OUString::fromUtf8(item->SourceText));
            return 0;
        }
        if (item->Kind == DrawSvg || item->Kind == DrawPng || item->Kind == DrawPictureFill)
        {
            SvMemoryStream stream(const_cast<void*>(item->Bytes), item->Length, StreamMode::READ);
            Graphic graphic;
            if (GraphicFilter::GetGraphicFilter().ImportGraphic(
                    graphic, item->Kind == DrawSvg ? u"object.svg" : u"object.png", stream))
                return 1;
            if (item->Kind == DrawPictureFill)
            {
                auto geometry = std::move(import.PictureClip);
                if (!geometry.count())
                    return 0;
                rtl::Reference<SdrObject> shape = new SdrPathObj(model, SdrObjKind::PathFill,
                                                                 std::move(geometry));
                shape->SetMergedItem(XLineStyleItem(css::drawing::LineStyle_NONE));
                shape->SetMergedItem(XFillStyleItem(css::drawing::FillStyle_BITMAP));
                shape->SetMergedItem(XFillBitmapItem(OUString(), graphic));
                shape->SetMergedItem(XFillBmpTileItem(false));
                shape->SetMergedItem(XFillBmpStretchItem(true));
                import.destination().NbcInsertObject(shape.get());
                return 0;
            }
            object = new SdrGrafObj(model, graphic, ofdObjectBounds(*item));
            if (item->BlendMode)
            {
                rtl::Reference<SdrObjGroup> group = new SdrObjGroup(model);
                auto& children = *group->GetSubList();
                if (item->BlendSource)
                {
                    rtl::Reference<SdrObjGroup> paths = new SdrObjGroup(model);
                    auto& source = *paths->GetSubList();
                    if (importOfdPath(model, source, *item->BlendSource))
                    {
                        if (source.GetObjCount() == 1)
                            children.NbcInsertObject(source.NbcRemoveObject(0).get());
                        else if (source.GetObjCount())
                            children.NbcInsertObject(paths.get());
                    }
                }
                if (!children.GetObjCount() && item->BlendLength)
                {
                    SvMemoryStream sourceStream(const_cast<void*>(item->BlendBytes),
                                                item->BlendLength, StreamMode::READ);
                    Graphic foreground;
                    if (!GraphicFilter::GetGraphicFilter().ImportGraphic(
                            foreground, u"object.png", sourceStream))
                    {
                        rtl::Reference<SdrObject> source
                            = new SdrGrafObj(model, foreground, ofdObjectBounds(*item));
                        children.NbcInsertObject(source.get());
                    }
                }
                if (children.GetObjCount() == 1)
                {
                    SvXMLAttrContainerItem attributes(SDRATTR_XMLATTRIBUTES);
                    attributes.AddAttr(u"loongofd"_ustr, u"urn:loongoffice:ofd:1.0"_ustr,
                                       u"ofd-blend-mode"_ustr, OUString::fromUtf8(item->BlendMode));
                    object->SetMergedItem(attributes);
                    children.NbcInsertObject(object.get());
                    object = std::move(group);
                }
            }
            if (item->SourceText && *item->SourceText)
                object->SetDescription(OUString::fromUtf8(item->SourceText));
            if (item->ImageCrop.Width > 0 && item->ImageCrop.Height > 0)
            {
                const auto& crop = item->ImageCrop;
                const MapMode map(MapUnit::Map100thMM);
                const auto& prefMap = graphic.GetPrefMapMode();
                const auto prefSize = graphic.GetPrefSize();
                const auto size = prefMap.GetMapUnit() == MapUnit::MapPixel
                    ? Application::GetDefaultDevice()->PixelToLogic(prefSize, map)
                    : OutputDevice::LogicToLogic(prefSize, prefMap, map);
                object->SetMergedItem(SdrGrafCropItem(
                    std::lround(size.Width() * crop.X), std::lround(size.Height() * crop.Y),
                    std::lround(size.Width() * (1 - crop.X - crop.Width)),
                    std::lround(size.Height() * (1 - crop.Y - crop.Height))));
            }
            if (item->TransformedImage)
            {
                const auto& m = item->ImageMatrix;
                basegfx::B2DHomMatrix transform;
                transform.set(0, 0, m.Xx * 100);
                transform.set(0, 1, m.Xy * 100);
                transform.set(0, 2, m.X * 100);
                transform.set(1, 0, m.Yx * 100);
                transform.set(1, 1, m.Yy * 100);
                transform.set(1, 2, m.Y * 100);
                object->TRSetBaseGeometry(transform, {});
            }
        }
        if (!object)
            return 1;
        import.destination().NbcInsertObject(object.get());
        return 0;
    }
    catch (...)
    {
        return 1;
    }
}
struct OfdNavigationEntry
{
    OUString Title;
    unsigned Depth;
    bool Bookmark;
    OfdPageMetadata::Link Link;
};

int32_t collectOfdNavigation(void* target, const OfdDrawObject* item)
{
    try
    {
        auto& entries = *static_cast<std::vector<OfdNavigationEntry>*>(target);
        entries.push_back({OUString::fromUtf8(
                               std::string_view(static_cast<const char*>(item->Bytes), item->Length)),
            item->Flags >> 1, bool(item->Flags & 1),
            {{}, OUString::fromUtf8(item->SourceText), item->TargetPage, {},
                item->DestinationType, item->DestinationFlags, item->Destination, item->DestinationZoom, {}}});
        return 0;
    }
    catch (...)
    {
        return 1;
    }
}

OUString makeOfdDestination(SdDrawDocument& document, const OfdPageMetadata::Link& link,
                            size_t& destinationCount, bool stableAnchor = false)
{
    auto* target = document.GetSdPage(link.Target, PageKind::Standard);
    if (!target)
        return {};
    OUString url = target->GetName();
    OUString title;
    switch (link.DestinationType)
    {
        case DestinationXYZ:
            if (link.DestinationFlags)
                title = u"OFD XYZ "_ustr + OUString::number(link.DestinationFlags)
                    + u" "_ustr + OUString::number(link.Zoom);
            break;
        case DestinationRectangle:
            if (link.DestinationFlags == 15 && link.Destination.Width > 0
                && link.Destination.Height > 0)
                title = u"OFD FitR"_ustr;
            break;
        case DestinationPage: title = u"OFD Fit"_ustr; break;
        case DestinationWidth: title = u"OFD FitH"_ustr; break;
        case DestinationHeight: title = u"OFD FitV"_ustr; break;
    }
    if (title.isEmpty() && stableAnchor)
        title = u"OFD page"_ustr;
    if (!title.isEmpty())
    {
        const auto& dest = link.Destination;
        const tools::Rectangle position(Point(drawUnit(dest.X), drawUnit(dest.Y)),
            link.DestinationType == DestinationRectangle
                ? Size(std::max(1L, drawUnit(dest.Width)),
                             std::max(1L, drawUnit(dest.Height)))
                      : Size(1, 1));
        rtl::Reference<SdrRectObj> anchor = new SdrRectObj(document, position);
        anchor->SetMergedItem(XLineStyleItem(css::drawing::LineStyle_NONE));
        anchor->SetMergedItem(XFillStyleItem(css::drawing::FillStyle_NONE));
        anchor->SetName(u"OFD destination "_ustr + OUString::number(++destinationCount));
        anchor->SetTitle(title);
        target->NbcInsertObject(anchor.get());
        url = anchor->GetName();
    }
    return url;
}

void saveOfdNavigation(SdDrawDocument& document, const std::vector<OfdNavigationEntry>& entries,
                       size_t& destinationCount)
{
    if (entries.empty() || !document.GetDocSh())
        return;
    tools::JsonWriter json;
    {
        auto array = json.startArray("entries");
        for (const auto& entry : entries)
        {
            auto item = json.startStruct();
            json.put("title", entry.Title);
            json.put("depth", entry.Depth);
            json.put("bookmark", entry.Bookmark);
            if (entry.Link.Target >= 0)
                json.put("target", makeOfdDestination(document, entry.Link, destinationCount, true));
            else if (!entry.Link.Uri.isEmpty())
                json.put("uri", entry.Link.Uri);
        }
    }
    auto properties = document.GetDocSh()->getDocProperties()->getUserDefinedProperties();
    properties->addProperty(sd::OFD_NAVIGATION_PROPERTY, css::beans::PropertyAttribute::REMOVABLE,
        css::uno::Any(OStringToOUString(json.finishAndGetAsOString(), RTL_TEXTENCODING_UTF8)));
}

}

bool sd::ImportOfdForEditing(SfxMedium& medium, SdDrawDocument& document)
{
    OfdEditSource source;
    if (!source.open(medium.GetPhysicalName()))
        return false;

    const bool wasLocked = document.isLocked();
    const bool undoEnabled = document.IsUndoEnabled();
    document.setLock(true);
    document.EnableUndo(false);
    comphelper::ScopeGuard restore([&] {
        document.EnableUndo(undoEnabled);
        document.setLock(wasLocked);
    });

    std::vector<OfdNavigationEntry> navigation;
    if (!source.visitNavigation(collectOfdNavigation, &navigation))
        return false;

    // Stage all pages before attaching their objects to the document.
    std::vector<rtl::Reference<SdrPage>> staged;
    std::vector<OfdPageMetadata> metadata(source.PageSizes.size());
    std::map<OUString, OUString> actionResources;
    staged.reserve(source.PageSizes.size());
    for (size_t index = 0; index < source.PageSizes.size(); ++index)
    {
        rtl::Reference<SdrPage> page = new SdrPage(document);
        OfdPageImport import{*page, metadata[index], medium, actionResources, {}, {}, {}, {}};
        if (!source.visitPage(index, importOfdObject, &import) || !import.Groups.empty()
            || !import.Objects.empty())
            return false;
        import.flushText();
        staged.push_back(std::move(page));
    }

    document.CreateFirstPages();
    sal_uInt16 duplicate = 0;
    for (size_t index = 1; index < staged.size(); ++index)
        duplicate = document.DuplicatePage(duplicate);
    auto* defaultMaster = document.GetMasterSdPage(0, PageKind::Standard);
    auto* defaultNotesMaster = document.GetMasterSdPage(0, PageKind::Notes);
    if (!defaultMaster || !defaultNotesMaster)
        return false;
    struct MasterPages { SdPage* Drawing; SdPage* Notes; };
    const auto& firstSize = source.PageSizes.front();
    defaultMaster->SetSize(firstSize);
    defaultMaster->SetBorder(0, 0, 0, 0);
    std::map<std::pair<tools::Long, tools::Long>, MasterPages> masters;
    masters.emplace(std::pair(firstSize.Width(), firstSize.Height()),
                    MasterPages{defaultMaster, defaultNotesMaster});
    size_t destinationCount = 0;
    size_t actionCount = 0;
    std::map<OUString, OUString> actionResourceNames;
    for (size_t index = 0; index < staged.size(); ++index)
    {
        SdPage* page = document.GetSdPage(index, PageKind::Standard);
        if (!page)
            return false;
        const auto& size = source.PageSizes[index];
        auto [master, inserted] = masters.try_emplace(std::pair(size.Width(), size.Height()));
        if (inserted)
        {
            auto* drawing = document.AddNewMasterPageFromExisting(defaultMaster, &document, false,
                u"OFD "_ustr + OUString::number(index + 1));
            if (!drawing)
                return false;
            auto* notes = document.GetMasterSdPage(masters.size() - 1, PageKind::Notes);
            if (!notes)
                return false;
            drawing->SetSize(size);
            master->second = {drawing, notes};
        }
        page->TRG_SetMasterPage(*master->second.Drawing);
        page->SetLayoutName(master->second.Drawing->GetLayoutName());
        if (auto* notes = document.GetSdPage(index, PageKind::Notes))
        {
            notes->TRG_SetMasterPage(*master->second.Notes);
            notes->SetLayoutName(master->second.Notes->GetLayoutName());
        }
        page->SetSize(size);
        page->SetBorder(0, 0, 0, 0);
        while (staged[index]->GetObjCount())
        {
            auto object = staged[index]->NbcRemoveObject(0);
            page->NbcInsertObject(object.get());
        }
        for (const auto& link : metadata[index].Links)
        {
            OUString url = link.Uri;
            if (link.EmbeddedAction)
            {
                const auto& action = *link.EmbeddedAction;
                auto properties = document.GetDocSh()->getDocProperties()->getUserDefinedProperties();
                const OUString name = u"OFD action "_ustr + OUString::number(++actionCount);
                auto [resource, newResource] = actionResourceNames.try_emplace(action.Resource);
                if (newResource)
                {
                    resource->second = u"LoongOffice OFD resource "_ustr
                        + OUString::number(actionResourceNames.size());
                    properties->addProperty(resource->second, css::beans::PropertyAttribute::REMOVABLE,
                        css::uno::Any(actionResources.at(action.Resource)));
                }
                const OUString descriptor = OUString::number(action.Type) + u"\n"
                    + action.Extension + u"\n" + action.Operator + u"\n"
                    + OUString::number(action.Volume) + u"\n" + OUString::number(action.Repeat ? 1 : 0)
                    + u"\n" + resource->second;
                properties->addProperty(u"LoongOffice "_ustr + name,
                    css::beans::PropertyAttribute::REMOVABLE, css::uno::Any(descriptor));
                url = u"#"_ustr + name;
            }
            else if (link.Target >= 0)
            {
                url = makeOfdDestination(document, link, destinationCount);
                if (url.isEmpty())
                    continue;
                url = u"#"_ustr + url;
            }
            auto object = link.Object;
            if (!object)
            {
                rtl::Reference<SdrRectObj> region = new SdrRectObj(document, link.Bounds);
                region->SetMergedItem(XLineStyleItem(css::drawing::LineStyle_NONE));
                region->SetMergedItem(XFillStyleItem(css::drawing::FillStyle_SOLID));
                region->SetMergedItem(XFillTransparenceItem(100));
                page->NbcInsertObject(region.get());
                object = region;
            }
            css::uno::Reference<css::beans::XPropertySet> properties(object->getUnoShape(),
                                                                    css::uno::UNO_QUERY_THROW);
            properties->setPropertyValue(u"OnClick"_ustr,
                css::uno::Any(link.Target >= 0 || link.EmbeddedAction ? css::presentation::ClickAction_BOOKMARK
                                              : css::presentation::ClickAction_DOCUMENT));
            properties->setPropertyValue(u"Bookmark"_ustr, css::uno::Any(url));
        }
        for (const auto& comment : metadata[index].Comments)
        {
            if (comment.Text.isEmpty() && comment.Author.isEmpty() && comment.Modified.isEmpty())
                continue;
            auto annotation = page->createAnnotation();
            annotation->setPosition({comment.Bounds.X, comment.Bounds.Y});
            annotation->setSize({comment.Bounds.Width, comment.Bounds.Height});
            annotation->setAuthor(comment.Author);
            annotation->getTextRange()->setString(comment.Text);
            css::util::DateTime date;
            if (sax::Converter::parseDateTime(date, comment.Modified))
                annotation->setDateTime(date);
            page->addAnnotation(annotation, -1);
        }
    }
    saveOfdNavigation(document, navigation, destinationCount);
    return true;
}
