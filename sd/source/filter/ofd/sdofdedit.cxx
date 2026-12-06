/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include <sdoffilter.hxx>
#include <OfdFastDocument.hxx>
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
#include <svx/svdview.hxx>
#include <svx/svdpagv.hxx>
#include <svx/sdr/contact/viewcontact.hxx>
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
#include <vcl/timer.hxx>
#include <vcl/virdev.hxx>
#include <sfx2/docfile.hxx>
#include <sfx2/progress.hxx>
#include <sdresid.hxx>
#include <strings.hrc>
#include <sax/tools/converter.hxx>
#include <com/sun/star/beans/XPropertySet.hpp>
#include <com/sun/star/presentation/ClickAction.hpp>
#include <unotools/streamwrap.hxx>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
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

// Owned, deep copy of one ofd_draw_object. The engine borrows every payload for
// the duration of its callback, so a background reader must copy the data before
// the page is closed. The mapping to Draw objects then runs on the main thread
// without touching the OFD parser again.
struct OfdDrawRecord
{
    OfdDrawObject Item{};
    std::vector<OfdDrawCommand> Commands;
    std::vector<uint8_t> Bytes;
    std::vector<uint8_t> ActionBytes;
    std::vector<uint8_t> BlendBytes;
    std::vector<double> TextAdvances;
    std::vector<OfdDrawStop> FillStops;
    std::vector<double> DashPattern;
    std::vector<OfdDrawCommand> ClipCommands;
    std::vector<OfdDrawClip> ClipRefs;
    std::string Font;
    std::string Author;
    std::string Modified;
    std::string AnnotationType;
    std::string AnnotationSubtype;
    std::string SourceText;
    std::string ActionExtension;
    std::string ActionOperator;
    std::string BlendMode;
    std::unique_ptr<OfdDrawRecord> Blend;
    // Filled for DrawPictureClip/DrawPictureFill while the page is parsed.
    basegfx::B2DPolyPolygon PictureClip;
    OfdDrawBox ProjectedBounds{};

    explicit OfdDrawRecord(const OfdDrawObject& source);
    // Fills Item with pointers into this record. The record must stay in place.
    OfdDrawObject& view();
    std::size_t payloadBytes() const;
};

OfdDrawRecord::OfdDrawRecord(const OfdDrawObject& source)
{
    Item.Kind = source.Kind;
    Item.Flags = source.Flags;
    Item.X = source.X;
    Item.Y = source.Y;
    Item.Width = source.Width;
    Item.Height = source.Height;
    Item.Fill = source.Fill;
    Item.Stroke = source.Stroke;
    Item.StrokeWidth = source.StrokeWidth;
    Item.Cap = source.Cap;
    Item.Join = source.Join;
    Item.FontSize = source.FontSize;
    Item.Baseline = source.Baseline;
    Item.Rotation = source.Rotation;
    Item.Dash = source.Dash;
    Item.Gap = source.Gap;
    Item.FillAngle = source.FillAngle;
    Item.TargetPage = source.TargetPage;
    Item.RectangularClip = source.RectangularClip;
    Item.Clip = source.Clip;
    Item.CharScale = source.CharScale;
    Item.TransformedImage = source.TransformedImage;
    Item.ImageMatrix = source.ImageMatrix;
    Item.DashPhase = source.DashPhase;
    Item.RadialGradient = source.RadialGradient;
    Item.GradientCenterX = source.GradientCenterX;
    Item.GradientCenterY = source.GradientCenterY;
    Item.MiterLimit = source.MiterLimit;
    Item.ImageCrop = source.ImageCrop;
    Item.DestinationType = source.DestinationType;
    Item.DestinationFlags = source.DestinationFlags;
    Item.Destination = source.Destination;
    Item.DestinationZoom = source.DestinationZoom;
    Item.ActionType = source.ActionType;
    Item.ActionVolume = source.ActionVolume;
    Item.ActionRepeat = source.ActionRepeat;
    if (source.Commands && source.CommandCount)
        Commands.assign(source.Commands, source.Commands + source.CommandCount);
    if (source.Bytes && source.Length)
    {
        const auto* bytes = static_cast<const uint8_t*>(source.Bytes);
        Bytes.assign(bytes, bytes + source.Length);
    }
    if (source.ActionBytes && source.ActionLength)
    {
        const auto* bytes = static_cast<const uint8_t*>(source.ActionBytes);
        ActionBytes.assign(bytes, bytes + source.ActionLength);
    }
    if (source.BlendBytes && source.BlendLength)
    {
        const auto* bytes = static_cast<const uint8_t*>(source.BlendBytes);
        BlendBytes.assign(bytes, bytes + source.BlendLength);
    }
    if (source.Font)
        Font = source.Font;
    if (source.Author)
        Author = source.Author;
    if (source.Modified)
        Modified = source.Modified;
    if (source.AnnotationType)
        AnnotationType = source.AnnotationType;
    if (source.AnnotationSubtype)
        AnnotationSubtype = source.AnnotationSubtype;
    if (source.SourceText)
        SourceText = source.SourceText;
    if (source.ActionExtension)
        ActionExtension = source.ActionExtension;
    if (source.ActionOperator)
        ActionOperator = source.ActionOperator;
    if (source.BlendMode)
        BlendMode = source.BlendMode;
    if (source.TextAdvances && source.TextAdvanceCount)
        TextAdvances.assign(source.TextAdvances, source.TextAdvances + source.TextAdvanceCount);
    if (source.FillStops && source.FillStopCount)
        FillStops.assign(source.FillStops, source.FillStops + source.FillStopCount);
    if (source.DashPattern && source.DashCount)
        DashPattern.assign(source.DashPattern, source.DashPattern + source.DashCount);
    if (source.Clips && source.ClipCount)
    {
        for (size_t i = 0; i < source.ClipCount; ++i)
            if (source.Clips[i].Commands && source.Clips[i].Count)
                ClipCommands.insert(ClipCommands.end(), source.Clips[i].Commands,
                                    source.Clips[i].Commands + source.Clips[i].Count);
        ClipRefs.reserve(source.ClipCount);
        size_t offset = 0;
        for (size_t i = 0; i < source.ClipCount; ++i)
        {
            ClipRefs.push_back({ClipCommands.data() + offset, source.Clips[i].Count,
                                source.Clips[i].EvenOdd});
            offset += source.Clips[i].Count;
        }
    }
    // The engine reports the projected picture bounds through the visitor, so
    // keep a writable destination for the view.
    ProjectedBounds = {source.X, source.Y, source.Width, source.Height};
    if (source.BlendSource)
        Blend = std::make_unique<OfdDrawRecord>(*source.BlendSource);
}

OfdDrawObject& OfdDrawRecord::view()
{
    Item.Commands = Commands.empty() ? nullptr : Commands.data();
    Item.CommandCount = Commands.size();
    Item.Bytes = Bytes.empty() ? nullptr : Bytes.data();
    Item.Length = Bytes.size();
    Item.Font = Font.empty() ? nullptr : Font.c_str();
    Item.TextAdvances = TextAdvances.empty() ? nullptr : TextAdvances.data();
    Item.TextAdvanceCount = TextAdvances.size();
    Item.FillStops = FillStops.empty() ? nullptr : FillStops.data();
    Item.FillStopCount = FillStops.size();
    Item.DashPattern = DashPattern.empty() ? nullptr : DashPattern.data();
    Item.DashCount = DashPattern.size();
    Item.Clips = ClipRefs.empty() ? nullptr : ClipRefs.data();
    Item.ClipCount = ClipRefs.size();
    Item.Author = Author.empty() ? nullptr : Author.c_str();
    Item.Modified = Modified.empty() ? nullptr : Modified.c_str();
    Item.AnnotationType = AnnotationType.empty() ? nullptr : AnnotationType.c_str();
    Item.AnnotationSubtype = AnnotationSubtype.empty() ? nullptr : AnnotationSubtype.c_str();
    Item.SourceText = SourceText.empty() ? nullptr : SourceText.c_str();
    Item.ActionExtension = ActionExtension.empty() ? nullptr : ActionExtension.c_str();
    Item.ActionOperator = ActionOperator.empty() ? nullptr : ActionOperator.c_str();
    Item.ActionBytes = ActionBytes.empty() ? nullptr : ActionBytes.data();
    Item.ActionLength = ActionBytes.size();
    Item.BlendMode = BlendMode.empty() ? nullptr : BlendMode.c_str();
    Item.BlendBytes = BlendBytes.empty() ? nullptr : BlendBytes.data();
    Item.BlendLength = BlendBytes.size();
    Item.ProjectedBounds = &ProjectedBounds;
    Item.BlendSource = Blend ? &Blend->view() : nullptr;
    return Item;
}

std::size_t OfdDrawRecord::payloadBytes() const
{
    std::size_t total = Bytes.size() + ActionBytes.size() + BlendBytes.size()
                        + Commands.size() * sizeof(OfdDrawCommand)
                        + ClipCommands.size() * sizeof(OfdDrawCommand) + SourceText.size()
                        + Font.size() + FillStops.size() * sizeof(OfdDrawStop);
    if (Blend)
        total += Blend->payloadBytes();
    return total;
}

// Page data decoupled from the Draw model: produced off the main thread and
// consumed incrementally by the object mapping.
struct OfdPageData
{
    std::deque<OfdDrawRecord> Items;
    std::size_t Bytes = 0;
};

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

    // Parses one page on the calling thread and returns data that no longer
    // depends on the parser or on the Draw model. The OFD document handle is
    // used by one thread at a time.
    bool visitPageData(int32_t index, OfdPageData& data);

};

struct OfdPageCollector;
int32_t collectOfdPageRecord(void* target, const OfdDrawObject* item);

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

// Resolves the projected area of a clipped picture. The engine asks the
// visitor for this area so that it can rasterize exactly the visible part, so
// the same computation runs while a page is parsed and when a page is built.
basegfx::B2DPolyPolygon ofdPictureClip(const OfdDrawObject& item)
{
    const auto& bounds = item.Clip;
    const basegfx::B2DRange range(bounds.X * 100, bounds.Y * 100,
        (bounds.X + bounds.Width) * 100, (bounds.Y + bounds.Height) * 100);
    auto geometry = basegfx::B2DPolyPolygon(basegfx::utils::createPolygonFromRect(range));
    for (size_t i = 0; i < item.ClipCount && geometry.count(); ++i)
    {
        const auto& clip = item.Clips[i];
        auto area = readOfdPath(clip.Commands, clip.Count);
        area.setClosed(true);
        if (!clip.EvenOdd)
            area = basegfx::utils::createNonzeroConform(area);
        if (!i && range.isInside(area.getB2DRange()))
            geometry = std::move(area);
        else
            geometry = basegfx::utils::clipPolyPolygonOnPolyPolygon(geometry, area, true, false);
    }
    return geometry;
}

struct OfdPageCollector
{
    OfdPageData Data;
    basegfx::B2DPolyPolygon PictureClip;
};

int32_t collectOfdPageRecord(void* target, const OfdDrawObject* item)
{
    auto& collector = *static_cast<OfdPageCollector*>(target);
    try
    {
        if (item->Kind == DrawPictureClip)
        {
            collector.PictureClip = ofdPictureClip(*item);
            const auto result = collector.PictureClip.getB2DRange();
            if (!result.isEmpty() && item->ProjectedBounds)
                *item->ProjectedBounds = {result.getMinX() / 100, result.getMinY() / 100,
                    result.getWidth() / 100, result.getHeight() / 100};
        }
        collector.Data.Items.emplace_back(*item);
        auto& record = collector.Data.Items.back();
        if (item->Kind == DrawPictureClip || item->Kind == DrawPictureFill)
            record.PictureClip = collector.PictureClip;
        collector.Data.Bytes += record.payloadBytes();
        return 0;
    }
    catch (...)
    {
        return 1;
    }
}

bool OfdEditSource::visitPageData(int32_t index, OfdPageData& data)
{
    ofd_page* page = nullptr;
    if (mLoadPage(mDocument, index, &page))
    {
        SAL_WARN("sd.ofd", "Unable to load OFD page " << index + 1 << " for editing");
        return false;
    }
    comphelper::ScopeGuard close([&] { mClosePage(page); });
    OfdPageCollector collector;
    uint32_t warnings = 0;
    const auto status = mVisit(page, collectOfdPageRecord, &collector, &warnings);
    if (warnings || status)
        SAL_WARN("sd.ofd", "OFD edit parse page " << index + 1 << " status " << status
                                                   << " warnings " << warnings);
    if (status)
        return false;
    data = std::move(collector.Data);
    return true;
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
            // Normally prepared while the page is parsed; kept for callers that
            // feed the mapping straight from the parser callback.
            import.PictureClip = ofdPictureClip(*item);
            const auto result = import.PictureClip.getB2DRange();
            if (!result.isEmpty() && item->ProjectedBounds)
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
// Incremental mapping from parsed page data to Draw objects. Both the full
// import and the deferred page conversion drive this builder so that object
// creation, layer order and metadata stay identical.
class OfdPageBuilder
{
public:
    OfdPageBuilder(SdrPage& page, OfdPageMetadata& metadata, SfxMedium& medium,
                   std::map<OUString, OUString>& actionResources)
        : mImport{ page, metadata, medium, actionResources, {}, {}, {}, {} }
    {
    }

    // Embedded fonts must be available before the page text is measured,
    // otherwise a fallback font changes glyph bounds and text/path decisions.
    bool activateFonts(OfdPageData& data)
    {
        for (auto& record : data.Items)
            if (record.Item.Kind == DrawFont && !activateOfdFont(mImport, record.view()))
                return false;
        return true;
    }

    // Maps one record. Time between calls is not part of the contract; callers
    // may pause after every record.
    bool next(OfdDrawRecord& record)
    {
        if (record.Item.Kind == DrawPictureClip)
        {
            // The projected area was resolved while the page was parsed.
            mImport.PictureClip = record.PictureClip;
            return true;
        }
        if (record.Item.Kind == DrawPictureFill)
            mImport.PictureClip = record.PictureClip;
        if (record.Item.Kind == DrawFont)
            return true; // Activated up front by activateFonts().
        return importOfdObject(&mImport, &record.view()) == 0;
    }

    bool finish()
    {
        mImport.flushText();
        return mImport.Groups.empty() && mImport.Objects.empty();
    }

    OfdPageMetadata& metadata() { return mImport.Metadata; }

private:
    OfdPageImport mImport;
};

// Bookkeeping shared by the full import and the deferred page conversion.
struct OfdImportContext
{
    SdDrawDocument& Document;
    SfxMedium& Medium;
    std::map<OUString, OUString> ActionResources;
    std::map<OUString, OUString> ActionResourceNames;
    size_t ActionCount = 0;
    size_t DestinationCount = 0;
    struct MasterPages
    {
        SdPage* Drawing = nullptr;
        SdPage* Notes = nullptr;
    };
    SdPage* DefaultMaster = nullptr;
    SdPage* DefaultNotesMaster = nullptr;
    std::map<std::pair<tools::Long, tools::Long>, MasterPages> Masters;
    // Optional stable page-identity resolver for cross-page destinations.
    std::function<SdPage*(int)> ResolveTarget;

    OfdImportContext(SdDrawDocument& document, SfxMedium& medium)
        : Document(document)
        , Medium(medium)
    {
    }

    bool initLayout(const Size& firstSize)
    {
        DefaultMaster = Document.GetMasterSdPage(0, PageKind::Standard);
        DefaultNotesMaster = Document.GetMasterSdPage(0, PageKind::Notes);
        if (!DefaultMaster || !DefaultNotesMaster)
            return false;
        // The first geometry reuses the default master page, exactly like the
        // synchronous import. Further sizes get their own master page pair.
        DefaultMaster->SetSize(firstSize);
        DefaultMaster->SetBorder(0, 0, 0, 0);
        Masters.emplace(std::pair(firstSize.Width(), firstSize.Height()),
                        MasterPages{ DefaultMaster, DefaultNotesMaster });
        return true;
    }
};

// Assigns the master pages, layout and page size that belong to the OFD page
// geometry. Repeated sizes share one master page pair.
bool applyOfdPageLayout(OfdImportContext& context, size_t index, SdPage& page, const Size& size)
{
    if (!context.DefaultMaster || !context.DefaultNotesMaster)
        return false;
    SdDrawDocument& document = context.Document;
    auto [master, inserted]
        = context.Masters.try_emplace(std::pair(size.Width(), size.Height()));
    if (inserted)
    {
        if (!master->second.Drawing)
        {
            auto* drawing = document.AddNewMasterPageFromExisting(context.DefaultMaster, &document,
                                                                  false,
                                                                  u"OFD "_ustr
                                                                      + OUString::number(index + 1));
            if (!drawing)
                return false;
            drawing->SetSize(size);
            master->second.Drawing = drawing;
        }
        if (!master->second.Notes)
        {
            master->second.Notes = document.GetMasterSdPage(context.Masters.size() - 1,
                                                            PageKind::Notes);
            if (!master->second.Notes)
                return false;
        }
    }
    page.TRG_SetMasterPage(*master->second.Drawing);
    page.SetLayoutName(master->second.Drawing->GetLayoutName());
    if (auto* notes = document.GetSdPage(index, PageKind::Notes))
    {
        notes->TRG_SetMasterPage(*master->second.Notes);
        notes->SetLayoutName(master->second.Notes->GetLayoutName());
    }
    page.SetSize(size);
    page.SetBorder(0, 0, 0, 0);
    return true;
}

// Creates destination anchors for cross-page links. The target page only needs
// to exist; it does not have to be converted yet. Resolving by stable page
// identity keeps a link valid when the page order is the same but the target
// page is still a reader preview.
SdPage* resolveOfdPage(SdDrawDocument& document, size_t index)
{
    if (index >= document.GetSdPageCount(PageKind::Standard))
        return nullptr;
    return document.GetSdPage(index, PageKind::Standard);
}

// Applies link targets and annotations of one OFD page to its Draw page.
OUString makeOfdDestination(SdDrawDocument& document, const OfdPageMetadata::Link& link,
                            size_t& destinationCount, bool stableAnchor,
                            const std::function<SdPage*(int)>& resolveTarget,
                            struct OfdPageCommit* commit);

// Records every mutation of a page commit. A failed conversion must leave the
// page exactly as it was: the reader preview stays visible, no half imported
// objects remain and no document property is left behind.
struct OfdPageCommit
{
    struct Anchor
    {
        SdrPage* Page;
        rtl::Reference<SdrObject> Object;
    };

    explicit OfdPageCommit(OfdImportContext& context)
        : Context(context)
        , Document(context.Document)
        // Property names and anchor names are handed out from these counters and
        // maps. A rolled back commit must hand out the same names again,
        // otherwise a retry would reference a property that no longer exists.
        , ActionResourceNames(context.ActionResourceNames)
        , ActionCount(context.ActionCount)
        , DestinationCount(context.DestinationCount)
    {
    }

    ~OfdPageCommit()
    {
        if (!Committed)
            rollback();
    }

    void noteAnchor(SdrPage& page, SdrObject& object) { Anchors.push_back({ &page, &object }); }

    // Pending user-defined document properties are written last: they are the
    // only commit step that can still fail after the page was changed.
    void addProperty(const OUString& name, const css::uno::Any& value)
    {
        Properties.emplace_back(name, value);
    }

    // Click actions need the UNO shape of an object, which only exists once the
    // object belongs to a live page, so they are applied after the swap.
    struct ClickAction
    {
        rtl::Reference<SdrObject> Object;
        bool Bookmark;
        OUString Url;
    };
    void addAction(rtl::Reference<SdrObject> object, bool bookmark, const OUString& url)
    {
        Actions.push_back({ std::move(object), bookmark, url });
    }

    bool applyActions()
    {
        for (const auto& action : Actions)
        {
            if (!action.Object.is())
                return false;
            try
            {
                css::uno::Reference<css::beans::XPropertySet> properties(
                    action.Object->getUnoShape(), css::uno::UNO_QUERY_THROW);
                properties->setPropertyValue(u"OnClick"_ustr,
                    css::uno::Any(action.Bookmark
                                      ? css::presentation::ClickAction_BOOKMARK
                                      : css::presentation::ClickAction_DOCUMENT));
                properties->setPropertyValue(u"Bookmark"_ustr, css::uno::Any(action.Url));
            }
            catch (const css::uno::Exception& error)
            {
                SAL_WARN("sd.ofd", "OFD link action failed: " << error.Message);
                return false;
            }
        }
        return true;
    }

    // Snapshot of the target page before the object swap.
    void noteTarget(SdPage& page)
    {
        Page = &page;
        Objects.clear();
        for (sal_uInt32 index = 0; index < page.GetObjCount(); ++index)
            Objects.push_back(page.GetObj(index));
        PageSize = page.GetSize();
        Borders = { page.GetLeftBorder(), page.GetUpperBorder(), page.GetRightBorder(),
                    page.GetLowerBorder() };
        HasMaster = page.TRG_HasMasterPage();
        if (HasMaster)
            Master = &page.TRG_GetMasterPage();
        Layout = page.GetLayoutName();
        Annotations = page.getAnnotations();
    }

    // Annotations are created on the live page, so record the state first.
    void noteAnnotations(SdPage& page) { Annotations = page.getAnnotations(); }

    bool applyProperties()
    {
        if (Properties.empty())
            return true;
        if (!Document.GetDocSh())
            return false;
        auto properties = Document.GetDocSh()->getDocProperties()->getUserDefinedProperties();
        for (auto& [name, value] : Properties)
        {
            try
            {
                properties->addProperty(name, css::beans::PropertyAttribute::REMOVABLE, value);
            }
            catch (const css::uno::Exception& error)
            {
                SAL_WARN("sd.ofd", "OFD page property failed: " << error.Message);
                return false;
            }
            AddedProperties.push_back(name);
        }
        Properties.clear();
        return true;
    }

    void commit() { Committed = true; }

    void rollback();

    OfdImportContext& Context;
    SdDrawDocument& Document;
    SdPage* Page = nullptr;
    std::vector<rtl::Reference<SdrObject>> Objects;
    std::vector<rtl::Reference<sdr::annotation::Annotation>> Annotations;
    std::vector<Anchor> Anchors;
    Size PageSize;
    std::array<sal_Int32, 4> Borders{};
    SdrPage* Master = nullptr;
    bool HasMaster = false;
    OUString Layout;
    std::vector<std::pair<OUString, css::uno::Any>> Properties;
    std::vector<OUString> AddedProperties;
    std::vector<ClickAction> Actions;
    // Metadata bookkeeping to restore on rollback.
    std::map<OUString, OUString> ActionResourceNames;
    size_t ActionCount = 0;
    size_t DestinationCount = 0;
    bool Committed = false;
};

void OfdPageCommit::rollback()
{
    // Restore the name bookkeeping before anything else: a retry must be able to
    // create the same action resources and destination anchors again.
    Context.ActionResourceNames = ActionResourceNames;
    Context.ActionCount = ActionCount;
    Context.DestinationCount = DestinationCount;
    // Undo the document properties next: they are the only change outside the
    // pages and they are cheap to remove.
    if (!AddedProperties.empty() && Document.GetDocSh())
    {
        try
        {
            auto container
                = Document.GetDocSh()->getDocProperties()->getUserDefinedProperties();
            css::uno::Reference<css::beans::XPropertySet> properties(container,
                                                                    css::uno::UNO_QUERY);
            for (const auto& name : AddedProperties)
                if (properties.is() && properties->getPropertySetInfo()->hasPropertyByName(name))
                    container->removeProperty(name);
        }
        catch (const css::uno::Exception& error)
        {
            SAL_WARN("sd.ofd", "OFD page property rollback failed: " << error.Message);
        }
        AddedProperties.clear();
    }
    // Destination anchors that were inserted into this or another page.
    for (auto& anchor : Anchors)
        if (anchor.Object.is() && anchor.Page
            && anchor.Object->getSdrPageFromSdrObject() == anchor.Page)
            anchor.Page->NbcRemoveObject(anchor.Object->GetOrdNum());
    Anchors.clear();
    if (!Page)
        return;
    // Restore the annotation list of the target page.
    const auto current = Page->getAnnotations();
    for (const auto& annotation : current)
        if (std::find(Annotations.begin(), Annotations.end(), annotation) == Annotations.end())
            Page->removeAnnotationNoNotify(annotation);
    // Restore the exact object list, including the reader preview.
    std::vector<rtl::Reference<SdrObject>> discarded;
    while (Page->GetObjCount())
        discarded.push_back(Page->NbcRemoveObject(0));
    for (const auto& object : Objects)
        Page->NbcInsertObject(object.get());
    Page->SetSize(PageSize);
    Page->SetLeftBorder(Borders[0]);
    Page->SetUpperBorder(Borders[1]);
    Page->SetRightBorder(Borders[2]);
    Page->SetLowerBorder(Borders[3]);
    if (Master)
        Page->TRG_SetMasterPage(*Master);
    else if (!HasMaster && Page->TRG_HasMasterPage())
        Page->TRG_ClearMasterPage();
    Page->SetLayoutName(Layout);
    Page->GetViewContact().ActionChanged();
    SAL_INFO("sd.ofd", "ofd-edit-rollback page=" << (Page->GetPageNum() + 1) / 2);
}

// Prepares the link targets of one OFD page: cross-page destinations, embedded
// action resources and the click actions of the staged link objects. Nothing is
// written to the target page here; document properties are recorded for last.
bool prepareOfdPageMetadata(OfdImportContext& context, OfdPageMetadata& metadata,
                            OfdPageCommit& commit)
{
    SdDrawDocument& document = context.Document;
    if (!document.GetDocSh())
        return false;
    for (auto& link : metadata.Links)
    {
        OUString url = link.Uri;
        if (link.EmbeddedAction)
        {
            const auto& action = *link.EmbeddedAction;
            const OUString name = u"OFD action "_ustr + OUString::number(++context.ActionCount);
            auto [resource, newResource] = context.ActionResourceNames.try_emplace(action.Resource);
            if (newResource)
            {
                const auto found = context.ActionResources.find(action.Resource);
                if (found == context.ActionResources.end())
                    return false;
                resource->second = u"LoongOffice OFD resource "_ustr
                                   + OUString::number(context.ActionResourceNames.size());
                commit.addProperty(resource->second, css::uno::Any(found->second));
            }
            const OUString descriptor = OUString::number(action.Type) + u"\n"
                                        + action.Extension + u"\n" + action.Operator + u"\n"
                                        + OUString::number(action.Volume) + u"\n"
                                        + OUString::number(action.Repeat ? 1 : 0) + u"\n"
                                        + resource->second;
            commit.addProperty(u"LoongOffice "_ustr + name, css::uno::Any(descriptor));
            url = u"#" + name;
        }
        else if (link.Target >= 0)
        {
            url = makeOfdDestination(document, link, context.DestinationCount, false,
                                     context.ResolveTarget, &commit);
            if (url.isEmpty())
                continue;
            url = u"#" + url;
        }
        if (!link.Object)
            continue;
        commit.addAction(link.Object, link.Target >= 0 || link.EmbeddedAction, url);
    }
    return true;
}

// Link regions without a source shape are part of the page content, so they are
// created with the other staged objects, before the swap.
void addOfdLinkRegions(OfdImportContext& context, OfdPageMetadata& metadata, SdrPage& staged)
{
    for (auto& link : metadata.Links)
    {
        if (link.Object || link.Target < 0 || link.EmbeddedAction)
            continue;
        rtl::Reference<SdrRectObj> region = new SdrRectObj(context.Document, link.Bounds);
        region->SetMergedItem(XLineStyleItem(css::drawing::LineStyle_NONE));
        region->SetMergedItem(XFillStyleItem(css::drawing::FillStyle_SOLID));
        region->SetMergedItem(XFillTransparenceItem(100));
        staged.NbcInsertObject(region.get());
        link.Object = std::move(region);
    }
}

// Annotations belong to the live page; the caller records the page state first.
void applyOfdPageAnnotations(SdPage& page, const OfdPageMetadata& metadata)
{
    for (const auto& comment : metadata.Comments)
    {
        if (comment.Text.isEmpty() && comment.Author.isEmpty() && comment.Modified.isEmpty())
            continue;
        auto annotation = page.createAnnotation();
        annotation->setPosition({ comment.Bounds.X, comment.Bounds.Y });
        annotation->setSize({ comment.Bounds.Width, comment.Bounds.Height });
        annotation->setAuthor(comment.Author);
        annotation->getTextRange()->setString(comment.Text);
        css::util::DateTime date;
        if (sax::Converter::parseDateTime(date, comment.Modified))
            annotation->setDateTime(date);
        page.addAnnotation(annotation, -1);
    }
}

// Applies one prepared page: link regions and destinations, the object swap,
// annotations and the document properties, all inside one transaction. Both the
// deferred editor and the full import use this function, so their object order,
// metadata and failure behaviour are identical.
//
// `failAfterSwap` is a test hook: returning true fails the commit after the
// page and the properties were changed, which proves the rollback.
bool applyOfdPageCommit(OfdImportContext& context, size_t index, const Size& size,
                        SdPage& page, SdrPage& staged, OfdPageMetadata& metadata,
                        SdrObject* preview, const std::function<bool()>& failAfterSwap)
{
    OfdPageCommit transaction(context);
    // Link regions belong to the page content and are built on the staged page,
    // which the transaction does not need to snapshot.
    addOfdLinkRegions(context, metadata, staged);
    // The snapshot must come before any page change: a link that targets its own
    // page inserts a destination anchor into this very page. Snapshotting after
    // that would restore the anchor on rollback, after it was already removed.
    transaction.noteTarget(page);
    if (!prepareOfdPageMetadata(context, metadata, transaction))
    {
        SAL_WARN("sd.ofd", "OFD page metadata failed on page " << index + 1);
        return false;
    }
    if (!applyOfdPageLayout(context, index, page, size))
        return false;
    const size_t position = preview ? preview->GetOrdNum() : page.GetObjCount();
    size_t inserted = 0;
    while (staged.GetObjCount())
    {
        auto object = staged.NbcRemoveObject(0);
        page.NbcInsertObject(object.get(), position + inserted);
        ++inserted;
    }
    if (preview && preview->getSdrPageFromSdrObject() == &page)
        page.NbcRemoveObject(preview->GetOrdNum());
    if (!transaction.applyActions())
        return false;
    transaction.noteAnnotations(page);
    applyOfdPageAnnotations(page, metadata);
    // Document properties are the last step: they can still throw, and they are
    // rolled back together with the page changes above.
    if (!transaction.applyProperties())
        return false;
    if (failAfterSwap && failAfterSwap())
        return false;
    transaction.commit();
    page.GetViewContact().ActionChanged();
    return true;
}

// Destinations of "OFD destination " anchors carry the PDF-like fit mode.
bool isOfdDestination(const SdrObject& object)
{
    return object.GetName().startsWith("OFD destination ");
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
                            size_t& destinationCount, bool stableAnchor,
                            const std::function<SdPage*(int)>& resolveTarget,
                            OfdPageCommit* commit)
{
    // Link targets are resolved by stable page identity: the target page may
    // still show the reader preview while the source page is converted.
    auto* target = resolveTarget ? resolveTarget(link.Target)
                                 : document.GetSdPage(link.Target, PageKind::Standard);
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
        if (commit)
            commit->noteAnchor(*target, *anchor);
        url = anchor->GetName();
    }
    return url;
}

void saveOfdNavigation(SdDrawDocument& document, const std::vector<OfdNavigationEntry>& entries,
                       size_t& destinationCount,
                       const std::function<SdPage*(int)>& resolveTarget)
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
                json.put("target", makeOfdDestination(document, entry.Link, destinationCount, true,
                                                      resolveTarget, nullptr));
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

    // Parse every page into data that does not depend on the parser, then run
    // the same single page conversion the deferred editor uses. The complete
    // import therefore produces exactly the objects of the on-demand path.
    OfdImportContext context(document, medium);
    std::vector<OfdPageMetadata> metadata(source.PageSizes.size());
    std::vector<rtl::Reference<SdrPage>> staged;
    staged.reserve(source.PageSizes.size());
    for (size_t index = 0; index < source.PageSizes.size(); ++index)
    {
        OfdPageData data;
        if (!source.visitPageData(index, data))
            return false;
        rtl::Reference<SdrPage> page = new SdrPage(document);
        OfdPageBuilder builder(*page, metadata[index], context.Medium, context.ActionResources);
        if (!builder.activateFonts(data))
            return false;
        for (auto& record : data.Items)
            if (!builder.next(record))
                return false;
        if (!builder.finish())
            return false;
        staged.push_back(std::move(page));
    }

    document.CreateFirstPages();
    sal_uInt16 duplicate = 0;
    for (size_t index = 1; index < staged.size(); ++index)
        duplicate = document.DuplicatePage(duplicate);
    if (!context.initLayout(source.PageSizes.front()))
        return false;
    for (size_t index = 0; index < staged.size(); ++index)
    {
        SdPage* page = document.GetSdPage(index, PageKind::Standard);
        if (!page)
            return false;
        // Same single page commit as the deferred editor: the target page is
        // snapshotted before it is touched and every step can be rolled back.
        if (!applyOfdPageCommit(context, index, source.PageSizes[index], *page, *staged[index],
                                metadata[index], nullptr, {}))
            return false;
    }
    saveOfdNavigation(document, navigation, context.DestinationCount, context.ResolveTarget);
    return true;
}
namespace
{
using OfdClock = std::chrono::steady_clock;
// Main thread budget for one object creation slice. Between slices the event
// loop runs, so painting, scrolling, page changes and closing stay responsive.
constexpr auto OfdBatchBudget = std::chrono::milliseconds(8);
// Parsed pages that wait for their object construction. Parsing an image heavy
// page is expensive, so a small cache keeps fast page changes cheap.
constexpr std::size_t OfdParsedPageLimit = 3;
constexpr std::size_t OfdParsedBytesLimit = 96 * 1024 * 1024;

long long ofdMicroseconds(OfdClock::time_point from)
{
    return std::chrono::duration_cast<std::chrono::microseconds>(OfdClock::now() - from).count();
}

// A page keeps its reader preview unless the user removed it. Destination
// anchors belong to cross-page links of other pages and are not user edits.
bool ofdPageUntouched(const SdrPage& page, const SdrObject* preview)
{
    for (sal_uInt32 i = 0; i < page.GetObjCount(); ++i)
    {
        const SdrObject* object = page.GetObj(i);
        if (object == preview)
            continue;
        if (!object->GetName().startsWith("OFD destination "))
            return false;
    }
    return true;
}
}

namespace sd
{

struct OfdFastDocument::Impl
{
    struct Page
    {
        sal_uInt64 Id = 0;
        Size PageSize;
        rtl::Reference<SdrObject> Preview;
        bool Prepared = false;
        bool Failed = false;
        // Time of the user's first explicit request, for the conversion timing.
        OfdClock::time_point Requested{};
        bool RequestPending = false;
    };
    struct Gate
    {
        OfdFastDocument::EditState State = OfdFastDocument::EditState::Ready;
        Link<bool, void> Changed;
    };
    struct Build
    {
        int Index = -1;
        sal_uInt64 Id = 0;
        std::shared_ptr<OfdPageData> Data;
        std::unique_ptr<OfdPageMetadata> Metadata;
        // The builder references the staged page and the metadata, so both must
        // outlive it: members are destroyed in reverse order.
        rtl::Reference<SdrPage> Staged;
        std::unique_ptr<OfdPageBuilder> Builder;
        std::size_t Cursor = 0;
        // The save barrier also converts pages that already carry user objects.
        bool Force = false;
        // The save barrier drives the batches itself and pumps the event loop.
        bool Synchronous = false;
    };
    enum class BatchResult
    {
        Done,
        More,
        Failed
    };

    SdDrawDocument& Doc;
    SfxMedium& Medium;
    OUString Path;
    std::vector<Page> Pages;
    OfdImportContext Context;
    bool LayoutReady = false;
    bool EditMode = false;
    std::atomic<int> Focus{ -1 };
    std::map<SdrView*, Gate> Gates;
    std::unique_ptr<Build> Current;
    Timer Batch{ "OFD page conversion" };

    // Background parsing. The OFD handle belongs to the worker thread.
    std::mutex Mutex;
    std::condition_variable Wake;
    std::condition_variable Delivered;
    std::deque<int> Queue;
    int Running = -1;
    bool Stop = false;
    std::map<int, std::shared_ptr<OfdPageData>> Parsed;
    std::set<int> ParseFailed;
    std::size_t ParsedBytes = 0;
    std::thread Worker;
    std::mutex EventMutex;
    ImplSVEvent* Event = nullptr;
    // Test hook: the next conversion of this page fails after the swap.
    int FailPage = -1;

    Impl(SdDrawDocument& document, SfxMedium& medium)
        : Doc(document)
        , Medium(medium)
        , Path(medium.GetPhysicalName())
        , Context(document, medium)
    {
        const sal_uInt16 count = Doc.GetSdPageCount(PageKind::Standard);
        Pages.reserve(count);
        for (sal_uInt16 i = 0; i < count; ++i)
        {
            const auto* page = Doc.GetSdPage(i, PageKind::Standard);
            Page entry;
            if (page)
            {
                entry.Id = page->GetUniqueID();
                entry.PageSize = page->GetSize();
                if (page->GetObjCount() == 1 && IsNativeOfdPage(*page))
                    entry.Preview = page->GetObj(0);
                entry.Prepared = !entry.Preview.is();
            }
            Pages.push_back(std::move(entry));
        }
        Context.ResolveTarget = [this](int index) { return resolvePage(index); };
        Batch.SetTimeout(1);
        Batch.SetInvokeHandler(LINK(this, Impl, BuildStep));
        Worker = std::thread([this] { workerLoop(); });
    }

    ~Impl()
    {
        {
            std::scoped_lock lock(Mutex);
            Stop = true;
            Queue.clear();
        }
        Wake.notify_all();
        if (Worker.joinable())
            Worker.join();
        Batch.Stop();
        {
            std::scoped_lock lock(EventMutex);
            if (Event)
            {
                Application::RemoveUserEvent(Event);
                Event = nullptr;
            }
        }
        Current.reset();
        std::scoped_lock lock(Mutex);
        Parsed.clear();
        ParsedBytes = 0;
    }

    void postEvent()
    {
        std::scoped_lock lock(EventMutex);
        if (!Event)
            Event = Application::PostUserEvent(LINK(this, Impl, DataArrived));
    }

    void pruneParsed()
    {
        const int keep = Focus.load();
        while (Parsed.size() > OfdParsedPageLimit
               || (ParsedBytes > OfdParsedBytesLimit && Parsed.size() > 1))
        {
            auto victim = Parsed.end();
            for (auto it = Parsed.begin(); it != Parsed.end(); ++it)
                if (it->first != keep)
                {
                    victim = it;
                    break;
                }
            if (victim == Parsed.end())
                break;
            ParsedBytes -= victim->second->Bytes;
            Parsed.erase(victim);
        }
    }

    void workerLoop()
    {
        // The parser handle is created, used and closed on this thread only.
        auto source = std::make_unique<OfdEditSource>();
        const bool opened = source->open(Path);
        if (!opened)
            SAL_WARN("sd.ofd", "Unable to open OFD for deferred editing: " << Path);
        for (;;)
        {
            int index = -1;
            {
                std::unique_lock lock(Mutex);
                Wake.wait(lock, [this] { return Stop || !Queue.empty(); });
                if (Stop)
                    break;
                index = Queue.front();
                Queue.pop_front();
                Running = index;
            }
            auto data = std::make_shared<OfdPageData>();
            const auto started = OfdClock::now();
            const bool ok = opened && source->visitPageData(index, *data);
            {
                std::scoped_lock lock(Mutex);
                Running = -1;
                if (ok)
                {
                    ParsedBytes += data->Bytes;
                    Parsed[index] = std::move(data);
                    pruneParsed();
                }
                else
                    ParseFailed.insert(index);
            }
            SAL_INFO("sd.ofd", "ofd-edit-parse page="
                                    << index + 1 << " success=" << ok << " total_us="
                                    << ofdMicroseconds(started));
            Delivered.notify_all();
            postEvent();
        }
        source.reset();
    }

    // Requests a page for the background parser. The newest request is the
    // current page and runs first; duplicates are merged.
    void requestPage(int index)
    {
        {
            std::scoped_lock lock(Mutex);
            if (Stop || index < 0 || size_t(index) >= Pages.size())
                return;
            Focus = index;
            if (Parsed.count(index) || Running == index)
                return;
            ParseFailed.erase(index);
            Queue.erase(std::remove(Queue.begin(), Queue.end(), index), Queue.end());
            Queue.push_front(index);
            // A long queue only delays the visible page. Pages that are dropped
            // are requested again when they become current.
            if (Queue.size() > 2)
                Queue.resize(2);
        }
        Wake.notify_all();
    }

    std::shared_ptr<OfdPageData> takeParsed(int index)
    {
        std::scoped_lock lock(Mutex);
        const auto found = Parsed.find(index);
        if (found == Parsed.end())
            return {};
        auto data = found->second;
        ParsedBytes -= data->Bytes;
        Parsed.erase(found);
        return data;
    }

    bool hasParsed(int index)
    {
        std::scoped_lock lock(Mutex);
        return Parsed.count(index) != 0;
    }

    void updateGate(SdrView& view, OfdFastDocument::EditState state)
    {
        auto& gate = Gates[&view];
        gate.State = state;
        const bool blocked = state != OfdFastDocument::EditState::Ready;
        if (auto* pageView = view.GetSdrPageView())
            pageView->SetContentReadOnly(blocked);
        if (blocked)
            view.UnmarkAllObj();
        gate.Changed.Call(blocked);
    }

    void setGate(int index, OfdFastDocument::EditState state)
    {
        for (auto& [view, gate] : Gates)
        {
            auto* pageView = view->GetSdrPageView();
            if (!pageView || pageView->GetPage()->IsMasterPage())
                continue;
            const int current = (int(pageView->GetPage()->GetPageNum()) - 1) / 2;
            if (current == index)
                updateGate(*view, state);
        }
    }

    void cancelBuild()
    {
        if (!Current)
            return;
        const int index = Current->Index;
        Current.reset();
        Batch.Stop();
        setGate(index, OfdFastDocument::EditState::Ready);
    }

    void failBuild()
    {
        const int index = Current ? Current->Index : -1;
        Current.reset();
        Batch.Stop();
        if (index >= 0)
        {
            Pages[index].Failed = true;
            setGate(index, OfdFastDocument::EditState::Failed);
        }
    }

    void startBuild(int index, std::shared_ptr<OfdPageData> data, bool force, bool synchronous)
    {
        auto* page = Doc.GetSdPage(index, PageKind::Standard);
        if (!page || page->GetUniqueID() != Pages[index].Id)
            return;
        auto build = std::make_unique<Build>();
        build->Index = index;
        build->Id = Pages[index].Id;
        build->Data = std::move(data);
        build->Metadata = std::make_unique<OfdPageMetadata>();
        build->Staged = new SdrPage(Doc);
        build->Builder = std::make_unique<OfdPageBuilder>(*build->Staged, *build->Metadata,
                                                         Context.Medium, Context.ActionResources);
        build->Force = force;
        build->Synchronous = synchronous;
        Current = std::move(build);
        if (!Current->Builder->activateFonts(*Current->Data))
        {
            failBuild();
            return;
        }
        setGate(index, OfdFastDocument::EditState::Preparing);
        const auto result = runBatch();
        if (result == BatchResult::More)
            Batch.Start();
    }

    BatchResult runBatch()
    {
        if (!Current)
            return BatchResult::Done;
        auto& build = *Current;
        const auto started = OfdClock::now();
        std::size_t items = 0;
        long long worst = 0;
        bool failed = false;
        {
            const bool changed = Doc.IsChanged();
            const bool modified = Doc.GetDocSh() && Doc.GetDocSh()->IsModified();
            const bool undo = Doc.IsUndoEnabled();
            Doc.EnableUndo(false);
            comphelper::ScopeGuard restore([&] {
                Doc.EnableUndo(undo);
                if (!changed)
                    Doc.SetChanged(false);
                if (Doc.GetDocSh() && !modified)
                    Doc.GetDocSh()->SetModified(false);
            });
            while (build.Cursor < build.Data->Items.size())
            {
                const auto itemStart = OfdClock::now();
                const bool ok = build.Builder->next(build.Data->Items[build.Cursor]);
                ++build.Cursor;
                ++items;
                worst = std::max(worst, ofdMicroseconds(itemStart));
                if (!ok)
                {
                    failed = true;
                    break;
                }
                // A single object is never split: font shaping, clipping and
                // big images are measured so an over-budget step stays visible.
                if (OfdClock::now() - started >= OfdBatchBudget)
                    break;
            }
        }
        SAL_INFO("sd.ofd", "ofd-edit-batch page="
                                << build.Index + 1 << " items=" << items << " cursor="
                                << build.Cursor << "/" << build.Data->Items.size() << " batch_us="
                                << ofdMicroseconds(started) << " max_item_us=" << worst);
        if (failed)
        {
            failBuild();
            return BatchResult::Failed;
        }
        if (build.Cursor < build.Data->Items.size())
            return BatchResult::More;
        return finishBuild() ? BatchResult::Done : BatchResult::Failed;
    }

    // Atomically replaces the reader preview of the page with the finished Draw
    // objects. A stale session, a missing page or a page the user already
    // changed keeps the preview and reports failure.
    bool commit(Build& build)
    {
        const auto commitStarted = OfdClock::now();
        auto* page = Doc.GetSdPage(build.Index, PageKind::Standard);
        if (!page || page->GetUniqueID() != build.Id)
        {
            SAL_WARN("sd.ofd", "OFD page conversion discarded, page " << build.Index + 1
                                                                    << " no longer exists");
            return false;
        }
        auto& entry = Pages[build.Index];
        SdrObject* preview = entry.Preview.get();
        if (preview && preview->getSdrPageFromSdrObject() != page)
            preview = nullptr;
        if (!preview && !build.Force)
            return false;
        if (!ofdPageUntouched(*page, preview) && !build.Force)
        {
            SAL_WARN("sd.ofd", "OFD page conversion discarded, page " << build.Index + 1
                                                                    << " was modified");
            return false;
        }
        // Everything below is transactional: a failure restores the preview, the
        // object list, the page format, destination anchors, annotations and the
        // document properties, so a retry starts from the same state.
        if (!LayoutReady)
        {
            if (!Context.initLayout(Pages.front().PageSize))
                return false;
            LayoutReady = true;
        }
        const int faultPage = FailPage;
        if (!applyOfdPageCommit(Context, build.Index, entry.PageSize, *page, *build.Staged,
                                *build.Metadata, preview,
                                [this, faultPage, index = build.Index] {
                                    if (faultPage != index)
                                        return false;
                                    FailPage = -1;
                                    SAL_INFO("sd.ofd", "ofd-edit-fault page=" << index + 1);
                                    return true;
                                }))
            return false;
        entry.Preview.clear();
        entry.Prepared = true;
        entry.Failed = false;
        SAL_INFO("sd.ofd", "ofd-edit-ready page="
                                << build.Index + 1 << " objects=" << page->GetObjCount()
                                << " commit_us=" << ofdMicroseconds(commitStarted) << " request_us="
                                << (entry.RequestPending ? ofdMicroseconds(entry.Requested) : -1));
        entry.RequestPending = false;
        return true;
    }

    bool finishBuild()
    {
        auto build = std::move(Current);
        Current.reset();
        Batch.Stop();
        if (!build)
            return false;
        const bool prepared = build->Builder->finish();
        bool committed = false;
        if (prepared)
        {
            const bool changed = Doc.IsChanged();
            const bool modified = Doc.GetDocSh() && Doc.GetDocSh()->IsModified();
            const bool undo = Doc.IsUndoEnabled();
            Doc.EnableUndo(false);
            try
            {
                committed = commit(*build);
            }
            catch (const css::uno::Exception& error)
            {
                SAL_WARN("sd.ofd", "OFD page commit failed: " << error.Message);
            }
            catch (const std::exception& error)
            {
                SAL_WARN("sd.ofd", "OFD page commit failed: " << error.what());
            }
            Doc.EnableUndo(undo);
            if (!changed)
                Doc.SetChanged(false);
            if (Doc.GetDocSh() && !modified)
                Doc.GetDocSh()->SetModified(false);
        }
        if (!committed)
        {
            Pages[build->Index].Failed = true;
            setGate(build->Index, OfdFastDocument::EditState::Failed);
            return false;
        }
        setGate(build->Index, OfdFastDocument::EditState::Ready);
        return true;
    }

    void processDelivery()
    {
        if (!EditMode || !Doc.GetDocSh())
            return;
        const int focus = Focus.load();
        if (focus < 0 || size_t(focus) >= Pages.size())
            return;
        auto& entry = Pages[focus];
        if (entry.Prepared || entry.Failed)
            return;
        if (Current)
        {
            // The data of the new current page is ready, so an older conversion
            // must not hold it back.
            if (Current->Index == focus || !hasParsed(focus))
                return;
            cancelBuild();
        }
        if (auto data = takeParsed(focus))
            startBuild(focus, std::move(data), false, false);
    }

    void setEditMode(bool enabled)
    {
        if (EditMode == enabled)
            return;
        EditMode = enabled;
        if (enabled)
            return;
        cancelBuild();
        Focus = -1;
        for (auto& [view, gate] : Gates)
            if (gate.State != OfdFastDocument::EditState::Ready)
                updateGate(*view, OfdFastDocument::EditState::Ready);
        {
            std::scoped_lock lock(Mutex);
            Queue.clear();
            ParseFailed.clear();
        }
        Wake.notify_all();
    }

    SdPage* resolvePage(int index) const
    {
        if (index < 0 || size_t(index) >= Pages.size())
            return nullptr;
        auto* page = Doc.GetSdPage(index, PageKind::Standard);
        if (!page || page->GetUniqueID() != Pages[index].Id)
            return nullptr;
        return page;
    }

    std::shared_ptr<OfdPageData> waitForPage(int index, SfxProgress* progress)
    {
        requestPage(index);
        for (;;)
        {
            {
                std::unique_lock lock(Mutex);
                const auto found = Parsed.find(index);
                if (found != Parsed.end())
                {
                    auto data = found->second;
                    ParsedBytes -= data->Bytes;
                    Parsed.erase(found);
                    return data;
                }
                if (ParseFailed.count(index) || Stop)
                    return {};
                Delivered.wait_for(lock, std::chrono::milliseconds(30));
            }
            // Keep the progress indicator and the window responsive while the
            // worker parses the next page.
            if (progress)
                SfxProgress::Reschedule();
        }
    }

    bool buildPageNow(int index, std::shared_ptr<OfdPageData> data)
    {
        startBuild(index, std::move(data), true, true);
        while (Current)
        {
            if (Batch.IsActive())
                Batch.Stop();
            const auto result = runBatch();
            if (result == BatchResult::More && Current)
            {
                if (Current->Synchronous)
                    SfxProgress::Reschedule();
                else
                    Batch.Start();
            }
        }
        return Pages[index].Prepared;
    }

    bool saveNavigation()
    {
        OfdEditSource source;
        if (!source.open(Path))
            return false;
        std::vector<OfdNavigationEntry> navigation;
        if (!source.visitNavigation(collectOfdNavigation, &navigation))
            return false;
        saveOfdNavigation(Doc, navigation, Context.DestinationCount, Context.ResolveTarget);
        return true;
    }

    DECL_LINK(BuildStep, Timer*, void);
    DECL_LINK(DataArrived, void*, void);
};

IMPL_LINK(OfdFastDocument::Impl, BuildStep, Timer*, /*timer*/, void)
{
    if (runBatch() == BatchResult::More)
        Batch.Start();
}

IMPL_LINK_NOARG(OfdFastDocument::Impl, DataArrived, void*, void)
{
    {
        std::scoped_lock lock(EventMutex);
        Event = nullptr;
    }
    processDelivery();
}

}

void SdDrawDocument::SetOfdFastDocument(std::unique_ptr<sd::OfdFastDocument> document)
{
    mpOfdFastDocument = std::move(document);
}

namespace sd
{

bool OfdFastDocument::Attach(SdDrawDocument& document, SfxMedium& medium)
{
    if (document.GetOfdFastDocument())
        return true;
    document.SetOfdFastDocument(
        std::unique_ptr<OfdFastDocument>(new OfdFastDocument(document, medium)));
    SAL_INFO("sd.ofd", "ofd-edit-attach pages=" << document.GetSdPageCount(PageKind::Standard));
    return document.GetOfdFastDocument() != nullptr;
}

OfdFastDocument::OfdFastDocument(SdDrawDocument& document, SfxMedium& medium)
    : m_impl(std::make_unique<Impl>(document, medium))
{
}

OfdFastDocument::~OfdFastDocument() = default;

void OfdFastDocument::SetEditMode(bool enabled) { m_impl->setEditMode(enabled); }

void OfdFastDocument::FailNextConversionForTest(sal_uInt16 pageIndex)
{
    m_impl->FailPage = pageIndex;
}

bool OfdFastDocument::IsEditMode() const { return m_impl->EditMode; }

void OfdFastDocument::RequestCurrentPage(SdrView& view, const Link<bool, void>& changed)
{
    auto& impl = *m_impl;
    if (changed.IsSet())
        impl.Gates[&view].Changed = changed;
    auto* pageView = view.GetSdrPageView();
    if (!pageView || pageView->GetPage()->IsMasterPage())
    {
        impl.updateGate(view, EditState::Ready);
        return;
    }
    SdrPage* page = pageView->GetPage();
    const int index = (int(page->GetPageNum()) - 1) / 2;
    if (index < 0 || size_t(index) >= impl.Pages.size()
        || impl.Pages[index].Id != page->GetUniqueID() || !impl.EditMode)
    {
        impl.updateGate(view, EditState::Ready);
        return;
    }
    impl.Focus = index;
    auto& entry = impl.Pages[index];
    if (entry.Prepared)
    {
        impl.updateGate(view, EditState::Ready);
        return;
    }
    // An explicit request for this page is the retry entry after a failure.
    entry.Failed = false;
    if (!entry.RequestPending)
    {
        entry.RequestPending = true;
        entry.Requested = OfdClock::now();
        SAL_INFO("sd.ofd", "ofd-edit-request page=" << index + 1);
    }
    impl.updateGate(view, EditState::Preparing);
    impl.requestPage(index);
    impl.processDelivery();
}

OfdFastDocument::EditState OfdFastDocument::GetEditState(const SdrView& view) const
{
    const auto found = m_impl->Gates.find(const_cast<SdrView*>(&view));
    return found == m_impl->Gates.end() ? EditState::Ready : found->second.State;
}

void OfdFastDocument::ForgetView(const SdrView& view)
{
    auto& impl = *m_impl;
    impl.Gates.erase(const_cast<SdrView*>(&view));
    if (!impl.Gates.empty())
        return;
    impl.cancelBuild();
    {
        std::scoped_lock lock(impl.Mutex);
        impl.Queue.clear();
    }
    impl.Wake.notify_all();
}

bool OfdFastDocument::PrepareForSave()
{
    if (!PrepareForExport())
        return false;
    return m_impl->saveNavigation();
}

bool OfdFastDocument::PrepareForExport()
{
    auto& impl = *m_impl;
    if (!impl.Doc.GetDocSh())
        return false;
    impl.cancelBuild();
    const sal_uInt16 count = impl.Doc.GetSdPageCount(PageKind::Standard);
    // A different page count cannot be serialized as the imported OFD document.
    if (count != impl.Pages.size())
        return false;
    if (!HasPendingPages())
        return true;
    std::unique_ptr<SfxProgress> progress;
    if (!Application::IsHeadlessModeEnabled() && count > 1)
        progress = std::make_unique<SfxProgress>(impl.Doc.GetDocSh(),
                                                 SdResId(STR_OFD_EXPORT_PREPARING), count);
    for (sal_uInt16 index = 0; index < count; ++index)
    {
        if (!impl.Pages[index].Prepared)
        {
            auto data = impl.waitForPage(index, progress.get());
            if (!data || !impl.buildPageNow(index, std::move(data)))
            {
                SAL_WARN("sd.ofd", "OFD page conversion for saving failed on page " << index + 1);
                return false;
            }
        }
        if (progress)
        {
            progress->SetState(index + 1);
            SfxProgress::Reschedule();
        }
    }
    return true;
}

bool OfdFastDocument::HasPendingPages() const { return GetPendingPageCount() != 0; }

sal_uInt16 OfdFastDocument::GetPendingPageCount() const
{
    sal_uInt16 pending = 0;
    for (const auto& page : m_impl->Pages)
        if (!page.Prepared)
            ++pending;
    return pending;
}

}
