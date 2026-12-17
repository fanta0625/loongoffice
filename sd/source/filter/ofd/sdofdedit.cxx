/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include <sdoffilter.hxx>
#include <OfdFastDocument.hxx>
#include <OfdThinStroke.hxx>
#include <ofdsdk.hxx>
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
#include <basegfx/numeric/ftools.hxx>
#include <basegfx/range/b2drange.hxx>
#include <basegfx/utils/bgradient.hxx>
#include <basegfx/vector/b2enums.hxx>
#include <comphelper/scopeguard.hxx>
#include <comphelper/base64.hxx>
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
#include <vcl/bitmap.hxx>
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
// The public SDK declarations are used directly. Only the owned deep copy below
// duplicates data, because the engine borrows every payload for the duration of
// one callback.
using OfdDrawObject = ofd_draw_object;
using OfdDrawCommand = ofd_draw_command;
using OfdDrawStop = ofd_draw_stop;
using OfdDrawClip = ofd_draw_clip;
using OfdDrawBox = ofd_box;
using OfdDrawCallback = ofd_draw_object_fn;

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
    // Filled for OFD_DRAW_PICTURE_CLIP/OFD_DRAW_PICTURE_FILL while the page is parsed.
    basegfx::B2DPolyPolygon PictureClip;
    OfdDrawBox ProjectedBounds{};

    explicit OfdDrawRecord(const OfdDrawObject& source);
    // Fills Item with pointers into this record. The record must stay in place.
    OfdDrawObject& view();
    std::size_t payloadBytes() const;
};

OfdDrawRecord::OfdDrawRecord(const OfdDrawObject& source)
{
    Item.kind = source.kind;
    Item.flags = source.flags;
    Item.bounds.x = source.bounds.x;
    Item.bounds.y = source.bounds.y;
    Item.bounds.width = source.bounds.width;
    Item.bounds.height = source.bounds.height;
    Item.fill_argb = source.fill_argb;
    Item.stroke_argb = source.stroke_argb;
    Item.stroke_mm = source.stroke_mm;
    Item.line_cap = source.line_cap;
    Item.line_join = source.line_join;
    Item.font_mm = source.font_mm;
    Item.baseline_mm = source.baseline_mm;
    Item.rotation_degrees = source.rotation_degrees;
    Item.text_direction_degrees = source.text_direction_degrees;
    Item.char_direction_degrees = source.char_direction_degrees;
    Item.dash_mm = source.dash_mm;
    Item.gap_mm = source.gap_mm;
    Item.fill_angle_tenths = source.fill_angle_tenths;
    Item.target_page = source.target_page;
    Item.rectangular_clip = source.rectangular_clip;
    Item.clip = source.clip;
    Item.char_scale = source.char_scale;
    Item.transformed_image = source.transformed_image;
    Item.image_matrix = source.image_matrix;
    Item.dash_phase_mm = source.dash_phase_mm;
    Item.radial_gradient = source.radial_gradient;
    Item.gradient_center_x = source.gradient_center_x;
    Item.gradient_center_y = source.gradient_center_y;
    Item.miter_limit = source.miter_limit;
    Item.image_crop = source.image_crop;
    Item.destination_type = source.destination_type;
    Item.destination_flags = source.destination_flags;
    Item.destination = source.destination;
    Item.destination_zoom = source.destination_zoom;
    Item.action_type = source.action_type;
    Item.action_volume = source.action_volume;
    Item.action_repeat = source.action_repeat;
    if (source.commands && source.command_count)
        Commands.assign(source.commands, source.commands + source.command_count);
    if (source.bytes && source.length)
    {
        const auto* bytes = static_cast<const uint8_t*>(source.bytes);
        Bytes.assign(bytes, bytes + source.length);
    }
    if (source.action_bytes && source.action_length)
    {
        const auto* bytes = static_cast<const uint8_t*>(source.action_bytes);
        ActionBytes.assign(bytes, bytes + source.action_length);
    }
    if (source.blend_bytes && source.blend_length)
    {
        const auto* bytes = static_cast<const uint8_t*>(source.blend_bytes);
        BlendBytes.assign(bytes, bytes + source.blend_length);
    }
    if (source.font_utf8)
        Font = source.font_utf8;
    if (source.author)
        Author = source.author;
    if (source.modified)
        Modified = source.modified;
    if (source.annotation_type)
        AnnotationType = source.annotation_type;
    if (source.annotation_subtype)
        AnnotationSubtype = source.annotation_subtype;
    if (source.source_text)
        SourceText = source.source_text;
    if (source.action_extension)
        ActionExtension = source.action_extension;
    if (source.action_operator)
        ActionOperator = source.action_operator;
    if (source.blend_mode)
        BlendMode = source.blend_mode;
    if (source.text_advances_mm && source.text_advance_count)
        TextAdvances.assign(source.text_advances_mm, source.text_advances_mm + source.text_advance_count);
    if (source.fill_stops && source.fill_stop_count)
        FillStops.assign(source.fill_stops, source.fill_stops + source.fill_stop_count);
    if (source.dash_pattern_mm && source.dash_count)
        DashPattern.assign(source.dash_pattern_mm, source.dash_pattern_mm + source.dash_count);
    if (source.clips && source.clip_count)
    {
        for (size_t i = 0; i < source.clip_count; ++i)
            if (source.clips[i].commands && source.clips[i].count)
                ClipCommands.insert(ClipCommands.end(), source.clips[i].commands,
                                    source.clips[i].commands + source.clips[i].count);
        ClipRefs.reserve(source.clip_count);
        size_t offset = 0;
        for (size_t i = 0; i < source.clip_count; ++i)
        {
            ClipRefs.push_back({ClipCommands.data() + offset, source.clips[i].count,
                                source.clips[i].even_odd});
            offset += source.clips[i].count;
        }
    }
    // The engine reports the projected picture bounds through the visitor, so
    // keep a writable destination for the view.
    ProjectedBounds = {source.bounds.x, source.bounds.y, source.bounds.width, source.bounds.height};
    if (source.blend_source)
        Blend = std::make_unique<OfdDrawRecord>(*source.blend_source);
}

OfdDrawObject& OfdDrawRecord::view()
{
    Item.commands = Commands.empty() ? nullptr : Commands.data();
    Item.command_count = Commands.size();
    Item.bytes = Bytes.empty() ? nullptr : Bytes.data();
    Item.length = Bytes.size();
    Item.font_utf8 = Font.empty() ? nullptr : Font.c_str();
    Item.text_advances_mm = TextAdvances.empty() ? nullptr : TextAdvances.data();
    Item.text_advance_count = TextAdvances.size();
    Item.fill_stops = FillStops.empty() ? nullptr : FillStops.data();
    Item.fill_stop_count = FillStops.size();
    Item.dash_pattern_mm = DashPattern.empty() ? nullptr : DashPattern.data();
    Item.dash_count = DashPattern.size();
    Item.clips = ClipRefs.empty() ? nullptr : ClipRefs.data();
    Item.clip_count = ClipRefs.size();
    Item.author = Author.empty() ? nullptr : Author.c_str();
    Item.modified = Modified.empty() ? nullptr : Modified.c_str();
    Item.annotation_type = AnnotationType.empty() ? nullptr : AnnotationType.c_str();
    Item.annotation_subtype = AnnotationSubtype.empty() ? nullptr : AnnotationSubtype.c_str();
    Item.source_text = SourceText.empty() ? nullptr : SourceText.c_str();
    Item.action_extension = ActionExtension.empty() ? nullptr : ActionExtension.c_str();
    Item.action_operator = ActionOperator.empty() ? nullptr : ActionOperator.c_str();
    Item.action_bytes = ActionBytes.empty() ? nullptr : ActionBytes.data();
    Item.action_length = ActionBytes.size();
    Item.blend_mode = BlendMode.empty() ? nullptr : BlendMode.c_str();
    Item.blend_bytes = BlendBytes.empty() ? nullptr : BlendBytes.data();
    Item.blend_length = BlendBytes.size();
    Item.projected_bounds = &ProjectedBounds;
    Item.blend_source = Blend ? &Blend->view() : nullptr;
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

class OfdEditSource
{
    ofd_document* mDocument = nullptr;

public:
    std::vector<Size> PageSizes;

    ~OfdEditSource()
    {
        if (mDocument)
            sd::ofd::api().close_document(mDocument);
    }

    bool open(const OUString& path)
    {
        const auto& api = sd::ofd::api();
        if (!api.ready)
            return false;
        if (auto status = api.open_file(OUStringToOString(path, RTL_TEXTENCODING_UTF8).getStr(),
                                        &mDocument))
        {
            SAL_WARN("sd.ofd", "Unable to open OFD for editing, status " << status << ": "
                                                                       << sd::ofd::statusString(status));
            return false;
        }

        const auto count = api.page_count(mDocument);
        if (count < 1 || count > 16000)
            return false;
        PageSizes.reserve(count);
        for (int32_t index = 0; index < count; ++index)
        {
            ofd_page* page = nullptr;
            if (api.load_page(mDocument, index, &page))
                return false;
            double width = 0;
            double height = 0;
            const auto status = api.page_size(page, &width, &height);
            api.close_page(page);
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
        return sd::ofd::api().visit_navigation(mDocument, callback, user) == 0;
    }

    bool visitPage(int32_t index, OfdDrawCallback callback, void* user)
    {
        const auto& api = sd::ofd::api();
        ofd_page* page = nullptr;
        if (api.load_page(mDocument, index, &page))
            return false;
        comphelper::ScopeGuard close([&] { api.close_page(page); });
        uint32_t warnings = 0;
        const auto status = api.visit_page_objects(page, callback, user, &warnings);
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
        : item.fill_stop_count ? css::drawing::FillStyle_GRADIENT : css::drawing::FillStyle_SOLID));
    object->SetMergedItem(XLineStyleItem(!stroke ? css::drawing::LineStyle_NONE
        : item.dash_mm > 0 ? css::drawing::LineStyle_DASH : css::drawing::LineStyle_SOLID));
    if (fill && item.fill_stop_count)
    {
        basegfx::BColorStops stops;
        basegfx::BColorStops transparencyStops;
        const auto firstAlpha = item.fill_stops[0].argb >> 24;
        bool varyingAlpha = false;
        for (size_t i = 0; i < item.fill_stop_count; ++i)
        {
            stops.emplace_back(item.fill_stops[i].offset, drawColor(item.fill_stops[i].argb).getBColor());
            const auto alpha = item.fill_stops[i].argb >> 24;
            const double transparency = 1 - alpha / 255.0;
            transparencyStops.emplace_back(item.fill_stops[i].offset,
                basegfx::BColor(transparency, transparency, transparency));
            varyingAlpha |= alpha != firstAlpha;
        }
        const auto kind = item.radial_gradient ? css::awt::GradientStyle_RADIAL
                                              : css::awt::GradientStyle_LINEAR;
        const basegfx::BGradient gradient(stops, kind, Degree10(item.fill_angle_tenths),
                                         item.gradient_center_x, item.gradient_center_y);
        object->SetMergedItem(XFillGradientItem(gradient));
        if (varyingAlpha)
            object->SetMergedItem(XFillFloatTransparenceItem(basegfx::BGradient(
                transparencyStops, kind, Degree10(item.fill_angle_tenths),
                item.gradient_center_x, item.gradient_center_y)));
        else
            object->SetMergedItem(XFillTransparenceItem(drawTransparency(item.fill_stops[0].argb)));
    }
    else if (fill)
    {
        object->SetMergedItem(XFillColorItem(OUString(), drawColor(item.fill_argb)));
        object->SetMergedItem(XFillTransparenceItem(drawTransparency(item.fill_argb)));
    }
    if (stroke)
    {
        object->SetMergedItem(XLineColorItem(OUString(), drawColor(item.stroke_argb)));
        object->SetMergedItem(XLineTransparenceItem(drawTransparency(item.stroke_argb)));
        object->SetMergedItem(XLineWidthItem(drawUnit(item.stroke_mm)));
        if (item.dash_mm > 0)
            object->SetMergedItem(XLineDashItem(XDash(css::drawing::DashStyle_RECT, 0, 0,
                                                      1, item.dash_mm * 100, item.gap_mm * 100)));
        constexpr css::drawing::LineCap caps[] = { css::drawing::LineCap_BUTT,
                                                    css::drawing::LineCap_ROUND,
                                                    css::drawing::LineCap_SQUARE };
        constexpr css::drawing::LineJoint joins[] = { css::drawing::LineJoint_MITER,
                                                        css::drawing::LineJoint_ROUND,
                                                        css::drawing::LineJoint_BEVEL };
        if (item.line_cap >= 0 && item.line_cap < 3)
            object->SetMergedItem(XLineCapItem(caps[item.line_cap]));
        if (item.line_join >= 0 && item.line_join < 3)
            object->SetMergedItem(XLineJointItem(joins[item.line_join]));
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
            return basegfx::B2DPoint(command.points[offset] * 100, command.points[offset + 1] * 100);
        };
        switch (command.kind)
        {
            case OFD_DRAW_MOVE: finish(); contour.append(point(0)); break;
            case OFD_DRAW_LINE: contour.append(point(0)); break;
            case OFD_DRAW_CURVE: contour.appendBezierSegment(point(0), point(2), point(4)); break;
            case OFD_DRAW_CLOSE: contour.setClosed(true); finish(); break;
            default: return {};
        }
    }
    finish();
    return geometry;
}

// One <Clip> element: its areas are a union and share the element's fill rule.
// The SDK already hands the paths over in page millimetres.
basegfx::B2DPolyPolygon ofdClipArea(const OfdDrawClip& clip)
{
    auto area = readOfdPath(clip.commands, clip.count);
    if (!area.count())
        return {};
    area.setClosed(true);
    if (!clip.even_odd)
        area = basegfx::utils::createNonzeroConform(area);
    return area;
}

// Intersects a page-space area with the clip rectangle and with every clip
// element of the object. Draw evaluates both as areas, so a path and a clipped
// picture share this one implementation.
basegfx::B2DRange ofdClipRect(const OfdDrawObject& item)
{
    return basegfx::B2DRange(item.clip.x * 100, item.clip.y * 100,
                             (item.clip.x + item.clip.width) * 100,
                             (item.clip.y + item.clip.height) * 100);
}

basegfx::B2DPolyPolygon ofdApplyClip(const OfdDrawObject& item, basegfx::B2DPolyPolygon area)
{
    if (item.rectangular_clip)
    {
        area = basegfx::utils::clipPolyPolygonOnRange(area, ofdClipRect(item), true, false);
    }
    for (size_t i = 0; i < item.clip_count && area.count(); ++i)
    {
        auto clipping = ofdClipArea(item.clips[i]);
        if (!clipping.count())
            return {};
        area = basegfx::utils::clipPolyPolygonOnPolyPolygon(area, clipping, true, false);
    }
    return area;
}

// Visible area of a plain image: its bounds intersected with the clip rectangle
// and every clip element. ABI 1 emits the full PNG plus that clip geometry,
// while the projected picture-fill records of the private fork are gone.
basegfx::B2DPolyPolygon ofdImageClip(const OfdDrawObject& item)
{
    if (!item.rectangular_clip && !item.clip_count)
        return {};
    const basegfx::B2DRange range(item.bounds.x * 100, item.bounds.y * 100,
        (item.bounds.x + item.bounds.width) * 100,
        (item.bounds.y + item.bounds.height) * 100);
    if (range.isEmpty())
        return {};
    return ofdApplyClip(item, basegfx::B2DPolyPolygon(basegfx::utils::createPolygonFromRect(range)));
}

// Rectangular source crop as fractions of the embedded image. Returns false
// when the clip cannot be expressed as a rectangular crop.
bool ofdImageCrop(const OfdDrawObject& item, ofd_box& crop)
{
    if (item.image_crop.width > 0 && item.image_crop.height > 0)
    {
        crop = item.image_crop;
        return true;
    }
    if (!item.rectangular_clip || item.transformed_image)
        return false;
    basegfx::B2DRange bounds(item.bounds.x * 100, item.bounds.y * 100,
        (item.bounds.x + item.bounds.width) * 100,
        (item.bounds.y + item.bounds.height) * 100);
    basegfx::B2DRange clip(item.clip.x * 100, item.clip.y * 100,
        (item.clip.x + item.clip.width) * 100,
        (item.clip.y + item.clip.height) * 100);
    bounds.intersect(clip);
    if (bounds.isEmpty())
        return false;
    const auto& page = item.bounds;
    const double x = (bounds.getMinX() / 100 - page.x) / page.width;
    const double y = (bounds.getMinY() / 100 - page.y) / page.height;
    const double width = bounds.getWidth() / 100 / page.width;
    const double height = bounds.getHeight() / 100 / page.height;
    if (x <= 0 && y <= 0 && x + width >= 1 && y + height >= 1)
        return false;
    crop = {x, y, width, height};
    return true;
}

basegfx::B2DPolyPolygon ofdPictureClip(const OfdDrawObject& item)
{
    const auto& bounds = item.clip;
    const basegfx::B2DRange range(bounds.x * 100, bounds.y * 100,
        (bounds.x + bounds.width) * 100, (bounds.y + bounds.height) * 100);
    auto geometry = basegfx::B2DPolyPolygon(basegfx::utils::createPolygonFromRect(range));
    for (size_t i = 0; i < item.clip_count && geometry.count(); ++i)
    {
        const auto& clip = item.clips[i];
        auto area = readOfdPath(clip.commands, clip.count);
        area.setClosed(true);
        if (!clip.even_odd)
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
        if (item->kind == OFD_DRAW_PICTURE_CLIP)
        {
            collector.PictureClip = ofdPictureClip(*item);
            const auto result = collector.PictureClip.getB2DRange();
            if (!result.isEmpty() && item->projected_bounds)
                *item->projected_bounds = {result.getMinX() / 100, result.getMinY() / 100,
                    result.getWidth() / 100, result.getHeight() / 100};
        }
        collector.Data.Items.emplace_back(*item);
        auto& record = collector.Data.Items.back();
        if (item->kind == OFD_DRAW_PICTURE_CLIP || item->kind == OFD_DRAW_PICTURE_FILL)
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
    const auto& api = sd::ofd::api();
    ofd_page* page = nullptr;
    if (api.load_page(mDocument, index, &page))
    {
        SAL_WARN("sd.ofd", "Unable to load OFD page " << index + 1 << " for editing");
        return false;
    }
    comphelper::ScopeGuard close([&] { api.close_page(page); });
    OfdPageCollector collector;
    uint32_t warnings = 0;
    const auto status = api.visit_page_objects(page, collectOfdPageRecord, &collector, &warnings);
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
    std::vector<double> pattern(item.dash_pattern_mm, item.dash_pattern_mm + item.dash_count);
    if (pattern.size() % 2)
        pattern.insert(pattern.end(), item.dash_pattern_mm, item.dash_pattern_mm + item.dash_count);
    for (auto& value : pattern)
        value *= 100;
    const double period = std::accumulate(pattern.begin(), pattern.end(), 0.0);
    double phase = std::fmod(item.dash_phase_mm * 100, period);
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
    const bool horizontal = item.fill_angle_tenths == 900 || item.fill_angle_tenths == 2700;
    const bool reverse = item.fill_angle_tenths == 1800 || item.fill_angle_tenths == 2700;
    const auto offset = [&](double position) {
        const double origin = horizontal ? original.getMinX() : original.getMinY();
        const double size = horizontal ? original.getWidth() : original.getHeight();
        const double value = (position - origin) / size;
        return std::clamp(reverse ? 1 - value : value, 0.0, 1.0);
    };
    const double first = item.radial_gradient
        ? std::clamp(1 - std::hypot(clipped.getWidth(), clipped.getHeight())
                         / std::hypot(original.getWidth(), original.getHeight()), 0.0, 1.0)
        : offset(horizontal ? (reverse ? clipped.getMaxX() : clipped.getMinX())
                            : (reverse ? clipped.getMaxY() : clipped.getMinY()));
    const double last = item.radial_gradient ? 1.0
        : offset(horizontal ? (reverse ? clipped.getMinX() : clipped.getMaxX())
                            : (reverse ? clipped.getMinY() : clipped.getMaxY()));
    const auto* begin = item.fill_stops;
    const auto* end = begin + item.fill_stop_count;
    const auto sample = [&](double t, bool fromRight) {
        const auto compare = [](const OfdDrawStop& stop, double position) {
            return stop.offset < position;
        };
        const auto* next = std::lower_bound(begin, end, t, compare);
        if (next != end && next->offset == t)
        {
            if (fromRight)
                while (next + 1 != end && next[1].offset == t)
                    ++next;
            return next->argb;
        }
        if (next == begin || next == end)
            return (next == begin ? begin : end - 1)->argb;
        const auto& previous = next[-1];
        const double weight = (t - previous.offset) / (next->offset - previous.offset);
        uint32_t color = 0;
        for (unsigned shift = 0; shift < 32; shift += 8)
        {
            const auto a = (previous.argb >> shift) & 0xff;
            const auto b = (next->argb >> shift) & 0xff;
            color |= static_cast<uint32_t>(std::lround(std::lerp(double(a), double(b), weight))) << shift;
        }
        return color;
    };

    std::vector<OfdDrawStop> stops{{0, sample(first, true)}};
    for (auto* stop = begin; stop != end; ++stop)
        if (stop->offset > first && stop->offset < last)
            stops.push_back({(stop->offset - first) / (last - first), stop->argb});
    stops.push_back({1, sample(last, false)});
    return stops;
}

bool importOfdPath(SdrModel& model, SdrObjList& destination, const OfdDrawObject& item)
{
    auto geometry = readOfdPath(item.commands, item.command_count);
    const bool fill = item.flags & OFD_DRAW_FILL;
    const bool stroke = item.flags & OFD_DRAW_STROKE;
    // Producers such as OFD R&W emit zero-size placeholder paths (for example
    // "M x y Q x y x y C") that have no drawable contour. Skip them instead of
    // failing the whole page conversion.
    if (!geometry.count())
        return true;
    const bool normalizeFill = fill && !(item.flags & OFD_DRAW_EVEN_ODD);
    // Clips are applied by expanding the fill and the stroke to their exact
    // area: a clip path has no Draw counterpart on a path object. The SDK also
    // reports the object boundary as rectangular_clip, so a clip list alone has
    // to select the same branch.
    const bool clipped = item.rectangular_clip || item.clip_count;
    const bool expandStroke = clipped || (item.flags & OFD_DRAW_CUSTOM_MITER);
    if (item.dash_count && !expandStroke)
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
        const auto clipArea = [&](basegfx::B2DPolyPolygon area) {
            return ofdApplyClip(item, std::move(area));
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
                if (item.fill_stop_count && clipped)
                {
                    stops = rebaseOfdGradient(item, geometry.getB2DRange(), area.getB2DRange());
                    style.fill_stops = stops.data();
                    style.fill_stop_count = stops.size();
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
            const auto centerlines = item.dash_count ? cutOfdDashes(geometry, item) : geometry;
            const double miterAngle = 2 * std::asin(1 / std::max(1.0, item.miter_limit));
            basegfx::B2DPolyPolygonVector outlines;
            for (sal_uInt32 index = 0; index < centerlines.count(); ++index)
            {
                const auto pieces = basegfx::utils::createAreaGeometry(
                    centerlines.getB2DPolygon(index), item.stroke_mm * 50,
                    joins[std::clamp(item.line_join, 0, 2)], caps[std::clamp(item.line_cap, 0, 2)],
                    basegfx::deg2rad(12.5), 0.4, miterAngle);
                // The edge, cap and join polygons can overlap and must be unioned.
                for (sal_uInt32 piece = 0; piece < pieces.count(); ++piece)
                    outlines.emplace_back(pieces.getB2DPolygon(piece));
            }
            auto area = clipArea(basegfx::utils::mergeToSinglePolyPolygon(outlines));
            if (area.count())
            {
                auto style = item;
                style.fill_argb = item.stroke_argb;
                style.fill_stop_count = 0;
                strokeObject = makeOfdPath(model, style, std::move(area), true, false);
                if (!fill && item.rectangular_clip && !item.clip_count && !item.dash_count
                    && !(item.flags & OFD_DRAW_CUSTOM_MITER) && item.stroke_mm > 0
                    && drawUnit(item.stroke_mm) <= 1)
                    strokeObject->AppendUserData(std::make_unique<sd::OfdThinStroke>(
                        static_cast<const SdrPathObj&>(*strokeObject), centerlines,
                        ofdClipRect(item), item.stroke_mm * 100));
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
    if (!fill && stroke && (item.stroke_argb >> 24) == 255 && geometry.count() > 1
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
    vcl::Font font(OUString::fromUtf8(item.font_utf8), Size(0, drawUnit(item.font_mm)));
    font.SetWeight(item.flags & OFD_DRAW_BOLD ? WEIGHT_BOLD : WEIGHT_NORMAL);
    font.SetItalic(item.flags & OFD_DRAW_ITALIC ? ITALIC_NORMAL : ITALIC_NONE);
    return font;
}

// Character formatting shared by every text object of one OFD run.
SfxItemSet ofdTextAttributes(SdrRectObj& object, const OfdDrawObject& item, const vcl::Font& font,
                             tools::Long size, sal_uInt16 charScale)
{
    auto attributes = SfxItemSet::makeFixedSfxItemSet<EE_ITEMS_START, EE_ITEMS_END>(
        *object.GetMergedItemSet().GetPool());
    const OUString& family = font.GetFamilyName();
    attributes.Put(SvxFontItem(FAMILY_DONTKNOW, family, OUString(), PITCH_DONTKNOW,
                               RTL_TEXTENCODING_UNICODE, EE_CHAR_FONTINFO));
    attributes.Put(SvxFontItem(FAMILY_DONTKNOW, family, OUString(), PITCH_DONTKNOW,
                               RTL_TEXTENCODING_UNICODE, EE_CHAR_FONTINFO_CJK));
    attributes.Put(SvxFontItem(FAMILY_DONTKNOW, family, OUString(), PITCH_DONTKNOW,
                               RTL_TEXTENCODING_UNICODE, EE_CHAR_FONTINFO_CTL));
    attributes.Put(SvxFontHeightItem(size, 100, EE_CHAR_FONTHEIGHT));
    attributes.Put(SvxFontHeightItem(size, 100, EE_CHAR_FONTHEIGHT_CJK));
    attributes.Put(SvxFontHeightItem(size, 100, EE_CHAR_FONTHEIGHT_CTL));
    attributes.Put(SvxWeightItem(font.GetWeight(), EE_CHAR_WEIGHT));
    attributes.Put(SvxWeightItem(font.GetWeight(), EE_CHAR_WEIGHT_CJK));
    attributes.Put(SvxWeightItem(font.GetWeight(), EE_CHAR_WEIGHT_CTL));
    attributes.Put(SvxPostureItem(font.GetItalic(), EE_CHAR_ITALIC));
    attributes.Put(SvxPostureItem(font.GetItalic(), EE_CHAR_ITALIC_CJK));
    attributes.Put(SvxPostureItem(font.GetItalic(), EE_CHAR_ITALIC_CTL));
    attributes.Put(SvxColorItem(drawColor(item.fill_argb), EE_CHAR_COLOR));
    if (charScale != 100)
        attributes.Put(SvxCharScaleWidthItem(charScale, EE_CHAR_FONTWIDTH));
    return attributes;
}

// One text object per character, for a run whose reading direction turns the
// glyphs away from the run axis. A Draw text object rotates all of its
// characters at once, so a single shape cannot show a horizontal run of rotated
// glyphs; the reader draws each glyph rotated by the object matrix, and the
// editable import reproduces that by placing one rotated shape per character
// along the run direction.
std::vector<rtl::Reference<SdrObject>> importOfdSplitText(SdrModel& model, const OfdDrawObject& item,
                                                          const OUString& text, const vcl::Font& font,
                                                          const FontMetric& metric, sal_uInt16 charScale)
{
    const auto size = font.GetFontSize().Height();
    const double widthScale = charScale / 100.0;
    ScopedVclPtrInstance<VirtualDevice> device;
    device->SetMapMode(MapMode(MapUnit::Map100thMM));
    device->SetFont(font);
    KernArray measured;
    measured.resize(text.getLength());
    device->GetTextArray(text, &measured);
    const auto naturalAdvance = [&](sal_Int32 start, sal_Int32 end) {
        return (measured[end - 1] - (start ? measured[start - 1] : 0.0)) * widthScale;
    };
    constexpr double pi = 3.14159265358979323846;
    const double radians = item.text_direction_degrees * pi / 180;
    const double stepX = std::cos(radians), stepY = std::sin(radians);
    // Each glyph of the run turns by its own CharDirection on top of the matrix
    // angle, exactly like the reader rotates every glyph about its own origin.
    const double glyphAngle = item.rotation_degrees + item.char_direction_degrees;
    double penX = item.bounds.x;
    double penY = item.baseline_mm;
    std::vector<rtl::Reference<SdrObject>> objects;
    for (sal_Int32 start = 0; start < text.getLength();)
    {
        sal_Int32 end = start + 1;
        if (end < text.getLength() && text[start] >= 0xd800 && text[start] <= 0xdbff
            && text[end] >= 0xdc00 && text[end] <= 0xdfff)
            ++end;
        const double natural = naturalAdvance(start, end);
        const double advance = size_t(start) < item.text_advance_count
                && item.text_advances_mm[start] > 0
            ? item.text_advances_mm[start] * 100
            : natural;
        const tools::Rectangle box(
            Point(drawUnit(penX), drawUnit(penY) - metric.GetAscent()),
            Size(std::lround(advance) + 3, metric.GetLineHeight()));
        rtl::Reference<SdrRectObj> object = new SdrRectObj(model, box, SdrObjKind::Text);
        object->SetMergedItem(XFillStyleItem(css::drawing::FillStyle_NONE));
        object->SetMergedItem(XLineStyleItem(css::drawing::LineStyle_NONE));
        object->SetMergedItem(makeSdrTextUpperDistItem(0));
        object->SetMergedItem(makeSdrTextLowerDistItem(0));
        object->SetMergedItem(makeSdrTextRightDistItem(0));
        object->SetMergedItem(makeSdrTextLeftDistItem(0));
        object->SetMergedItem(makeSdrTextAutoGrowHeightItem(false));
        object->SetMergedItem(makeSdrTextAutoGrowWidthItem(false));
        object->SetMergedItem(makeSdrTextWordWrapItem(false));
        object->NbcSetText(text.copy(start, end - start));
        object->SetMergedItemSet(ofdTextAttributes(*object, item, font, size, charScale));
        object->SetMergedItem(SdrTextHorzAdjustItem(SDRTEXTHORZADJUST_LEFT));
        object->SetSnapRect(box);
        // Draw measures a positive shape rotation counter-clockwise on screen,
        // the OFD matrix angle clockwise (y axis down), so the angle is negated.
        if (glyphAngle)
            object->SdrAttrObj::NbcRotate(Point(drawUnit(penX), drawUnit(penY)),
                                          Degree100(std::lround(-glyphAngle * 100)));
        objects.push_back(std::move(object));
        penX += advance / 100 * stepX;
        penY += advance / 100 * stepY;
        start = end;
    }
    return objects;
}

std::vector<rtl::Reference<SdrObject>> importOfdText(SdrModel& model, const OfdDrawObject& item)
{
    const auto font = ofdTextFont(item);
    const OUString text = OUString::fromUtf8(
        std::string_view(static_cast<const char*>(item.bytes), item.length));
    const auto size = font.GetFontSize().Height();
    ScopedVclPtrInstance<VirtualDevice> device;
    device->SetMapMode(MapMode(MapUnit::Map100thMM));
    device->SetFont(font);
    const auto metric = device->GetFontMetric();
    const auto charScale = static_cast<sal_uInt16>(std::lround(item.char_scale * 100));
    const double widthScale = charScale / 100.0;
    const double runAngle = item.text_direction_degrees;
    // The angle a single shape takes: the matrix angle plus the glyph's own
    // CharDirection turn, which the reader applies about each glyph origin.
    const double glyphAngle = item.rotation_degrees + item.char_direction_degrees;
    // Only a run of several glyphs needs one shape per character: a single
    // glyph is turned by rotating its shape. The run direction of a lone glyph
    // is just the matrix' local y axis and says nothing about how the glyph
    // faces, so the two angles always differ by 90 degrees for punctuation and
    // the lone CJK characters Foxit writes as separate objects of a rotated
    // line (see the circled characters of 10页.ofd); rotating such a shape by
    // the run direction left that glyph upright.
    const bool glyphOffRunAxis = std::abs(glyphAngle - runAngle) > 0.5;
    if (glyphOffRunAxis && text.getLength() > 1)
        return importOfdSplitText(model, item, text, font, metric, charScale);
    // A run that fits in one shape faces one direction, so its shape follows
    // the glyph angle; that equals the run direction unless the run is a single
    // glyph.
    const double shapeAngle = glyphOffRunAxis ? glyphAngle : runAngle;

    auto width = std::lround(device->GetTextWidth(text) * widthScale);
    KernArray advances;
    if (item.text_advance_count)
    {
        advances.resize(text.getLength());
        device->GetTextArray(text, &advances);
        // GetTextArray reports the cumulative position of every UTF-16 code
        // unit, so the natural width of the last glyph is the difference to
        // its predecessor. A single glyph has no predecessor: its own
        // position is its width. Empty text yields no advances at all, and a
        // failed layout can leave fewer entries than text_advance_count.
        const double lastNatural = advances.empty()
            ? 0.0
            : (advances.size() > 1 ? advances.back() - advances[advances.size() - 2]
                                   : advances.back());
        double laidOutWidth = lastNatural * widthScale;
        for (size_t i = 0; i < item.text_advance_count; ++i)
            laidOutWidth += item.text_advances_mm[i] * 100;
        width = std::max(width, std::lround(laidOutWidth));
    }
    const tools::Rectangle bounds(
        Point(drawUnit(item.bounds.x), drawUnit(item.baseline_mm) - metric.GetAscent()),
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
    const auto attributes = ofdTextAttributes(*object, item, font, size, charScale);
    object->SetMergedItemSet(attributes);
    object->SetMergedItem(SdrTextHorzAdjustItem(SDRTEXTHORZADJUST_LEFT));
    if (item.text_advance_count)
    {
        Outliner outliner(attributes.GetPool(), OutlinerMode::TextObject);
        outliner.SetText(*object->GetOutlinerParaObject());
        auto tracking = SfxItemSet::makeFixedSfxItemSet<EE_CHAR_KERNING, EE_CHAR_KERNING>(
            *attributes.GetPool());
        const size_t kernCount = std::min<size_t>(item.text_advance_count, advances.size());
        for (size_t i = 0; i < kernCount; ++i)
        {
            const auto natural = (advances[i] - (i ? advances[i - 1] : 0.0)) * widthScale;
            const auto extra = std::clamp(std::lround(item.text_advances_mm[i] * 100 - natural),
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
    // See importOfdSplitText(): the OFD angle counts clockwise on screen.
    if (shapeAngle)
        object->SdrAttrObj::NbcRotate(Point(drawUnit(item.bounds.x), drawUnit(item.baseline_mm)),
                                     Degree100(std::lround(-shapeAngle * 100)));
    return {std::move(object)};
}

rtl::Reference<SdrObject> tryOfdShapedText(SdrModel& model, const OfdDrawObject& item)
{
    // The fast path replaces the path with editable text and therefore has no
    // way to keep a clip: fall back to the clipped path for those objects.
    if (!item.source_text || !item.font_utf8 || !item.font_mm || (item.fill_argb >> 24) != 255
        || item.rectangular_clip || item.clip_count)
        return {};
    const OUString text = OUString::fromUtf8(item.source_text);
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
    auto original = readOfdPath(item.commands, item.command_count);
    if (!original.count() || original.count() > 256)
        return {};
    const auto originalBounds = original.getB2DRange();
    const auto shapedBounds = shaped.getB2DRange();
    if (shapedBounds.getWidth() <= 0)
        return {};
    const auto scaling = std::lround(originalBounds.getWidth() / shapedBounds.getWidth() * 100);
    const double baseline = originalBounds.getMinY() - shapedBounds.getMinY();
    if (scaling < 95 || scaling > 105 || std::abs(baseline - item.baseline_mm * 100) > 30)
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
    converted.bounds.x = x / 100;
    converted.char_scale = sx;
    converted.baseline_mm = baseline / 100;
    converted.bytes = item.source_text;
    converted.length = std::char_traits<char>::length(item.source_text);
    auto objects = importOfdText(model, converted);
    // A run that needs one object per character cannot replace a clipped path.
    return objects.size() == 1 ? std::move(objects.front()) : rtl::Reference<SdrObject>();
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
    run.Item.bytes = run.Text.data();
    run.Item.length = run.Text.size();
    run.Item.font_utf8 = run.Font.c_str();
    run.Item.text_advances_mm = run.Advances.data();
    run.Item.text_advance_count = run.ApplyAdvances ? run.Advances.size() : 0;
    for (auto& object : importOfdText(Page.getSdrModelFromSdrPage(), run.Item))
        destination().NbcInsertObject(object.get());
    PendingText.reset();
}

void OfdPageImport::appendText(const OfdDrawObject& item)
{
    const std::string_view utf8(static_cast<const char*>(item.bytes), item.length);
    const auto text = OUString::fromUtf8(utf8);
    if (text.isEmpty())
        return;
    if (item.rotation_degrees || item.char_direction_degrees
        || std::any_of(text.getStr(), text.getStr() + text.getLength(),
                       [](sal_Unicode ch) {
                           return (ch >= 0xd800 && ch <= 0xdfff)
                                  || (ch >= 0x0590 && ch <= 0x097f);
                       }))
    {
        flushText();
        for (auto& object : importOfdText(Page.getSdrModelFromSdrPage(), item))
            destination().NbcInsertObject(object.get());
        return;
    }

    ScopedVclPtrInstance<VirtualDevice> device;
    device->SetMapMode(MapMode(MapUnit::Map100thMM));
    device->SetFont(ofdTextFont(item));
    KernArray measured;
    device->GetTextArray(text, &measured);
    const double scale = std::lround(item.char_scale * 100) / 10000.0;
    std::vector<double> advances;
    advances.reserve(text.getLength() - 1);
    for (sal_Int32 i = 0; i + 1 < text.getLength(); ++i)
    {
        const double natural = (measured[i] - (i ? measured[i - 1] : 0.0)) * scale;
        advances.push_back(size_t(i) < item.text_advance_count ? item.text_advances_mm[i] : natural);
    }
    const auto lastOrigin = item.bounds.x + std::accumulate(advances.begin(), advances.end(), 0.0);
    const auto lastWidth = (measured.back() - (text.getLength() > 1
        ? measured[text.getLength() - 2] : 0.0)) * scale;
    if (PendingText)
    {
        auto& run = *PendingText;
        const double gap = item.bounds.x - run.LastOrigin - run.LastWidth;
        // Keep ligatures from forming across separate OFD runs.
        const bool ligature = (run.Text.back() == 'f'
            && (utf8.front() == 'i' || utf8.front() == 'l' || utf8.front() == 'f'));
        if (run.Item.baseline_mm == item.baseline_mm && run.Item.flags == item.flags
            && run.Item.fill_argb == item.fill_argb && run.Item.font_mm == item.font_mm
            && run.Item.char_scale == item.char_scale && run.Font == item.font_utf8
            && item.bounds.x > run.LastOrigin && gap >= -item.font_mm * 0.12
            && gap <= item.font_mm * 0.18 && !ligature && run.Text.size() + utf8.size() <= 4096)
        {
            run.Advances.push_back(item.bounds.x - run.LastOrigin);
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
    PendingText.emplace(TextRun{item, std::string(utf8), item.font_utf8, std::move(advances),
                                lastOrigin, lastWidth, item.text_advance_count != 0});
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
    const OUString name = OUString::fromUtf8(item.font_utf8);
    if (!document.GetDocSh() || name.isEmpty() || !item.length)
        return false;
    auto* device = Application::GetDefaultDevice();
    if (device->IsFontAvailable(name))
    {
        const auto url = EmbeddedFontsManager::fontFileUrl(name, FAMILY_DONTKNOW, ITALIC_NONE,
            item.flags & OFD_DRAW_BOLD ? WEIGHT_BOLD : WEIGHT_NORMAL, PITCH_DONTKNOW,
            EmbeddedFontsManager::FontRights::EditingAllowed);
        if (url.isEmpty())
            return false;
        SvFileStream font(url, StreamMode::READ);
        if (font.TellEnd() != item.length)
            return false;
        std::vector<unsigned char> installed(item.length);
        if (font.ReadBytes(installed.data(), installed.size()) != installed.size()
            || !std::equal(installed.begin(), installed.end(),
                           static_cast<const unsigned char*>(item.bytes)))
            return false;
    }
    else
    {
        auto stream = std::make_unique<SvMemoryStream>(const_cast<void*>(item.bytes), item.length,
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

// Source crop as fractions of the embedded image. A source crop and a bitmap
// fill both stretch the kept source region over their own geometry, so a
// clipped image has to be placed at the visible part itself.
Graphic ofdCropGraphic(const Graphic& graphic, double left, double top, double right,
                       double bottom)
{
    left = std::clamp(left, 0.0, 1.0);
    top = std::clamp(top, 0.0, 1.0);
    right = std::clamp(right, 0.0, 1.0);
    bottom = std::clamp(bottom, 0.0, 1.0);
    if (right - left >= 1.0 && bottom - top >= 1.0)
        return graphic;
    Bitmap bitmap = graphic.GetBitmap();
    const Size pixels = bitmap.GetSizePixel();
    const tools::Rectangle crop(
        Point(std::lround(left * pixels.Width()), std::lround(top * pixels.Height())),
        Size(std::lround((right - left) * pixels.Width()),
             std::lround((bottom - top) * pixels.Height())));
    if (crop.GetWidth() <= 0 || crop.GetHeight() <= 0 || !bitmap.Crop(crop))
        return graphic;
    return Graphic(bitmap);
}

void applyOfdSourceCrop(SdrObject& object, const Graphic& graphic, const ofd_box& crop)
{
    const MapMode map(MapUnit::Map100thMM);
    const auto& prefMap = graphic.GetPrefMapMode();
    const auto prefSize = graphic.GetPrefSize();
    const auto size = prefMap.GetMapUnit() == MapUnit::MapPixel
        ? Application::GetDefaultDevice()->PixelToLogic(prefSize, map)
        : OutputDevice::LogicToLogic(prefSize, prefMap, map);
    object.SetMergedItem(SdrGrafCropItem(
        std::lround(size.Width() * crop.x), std::lround(size.Height() * crop.y),
        std::lround(size.Width() * (1 - crop.x - crop.width)),
        std::lround(size.Height() * (1 - crop.y - crop.height))));
}

rtl::Reference<SdrObject> makeOfdBitmapShape(SdrModel& model, basegfx::B2DPolyPolygon geometry,
                                            const Graphic& fill, const OfdDrawObject& item)
{
    rtl::Reference<SdrObject> shape = new SdrPathObj(model, SdrObjKind::PathFill,
                                                     std::move(geometry));
    shape->SetMergedItem(XLineStyleItem(css::drawing::LineStyle_NONE));
    shape->SetMergedItem(XFillStyleItem(css::drawing::FillStyle_BITMAP));
    shape->SetMergedItem(XFillBitmapItem(OUString(), fill));
    shape->SetMergedItem(XFillBmpTileItem(false));
    shape->SetMergedItem(XFillBmpStretchItem(true));
    if (item.blend_mode)
    {
        SvXMLAttrContainerItem attributes(SDRATTR_XMLATTRIBUTES);
        attributes.AddAttr(u"loongofd"_ustr, u"urn:loongoffice:ofd:1.0"_ustr,
                           u"ofd-blend-mode"_ustr, OUString::fromUtf8(item.blend_mode));
        shape->SetMergedItem(attributes);
    }
    if (item.source_text && *item.source_text)
        shape->SetDescription(OUString::fromUtf8(item.source_text));
    return shape;
}

// Placement of an image whose geometry comes from image_matrix. ABI 1 maps the
// object's unit square through that matrix and reports the clips in page
// millimetres, so the drawn area, the visible area and the visible source
// rectangle are all derived from it. bounds only covers the Boundary box of the
// image and is not the drawn area when a CTM is present.
struct OfdImagePlacement
{
    basegfx::B2DHomMatrix ToPage;    // unit square -> page, 1/100 mm
    basegfx::B2DRange Source;        // visible part in unit-square fractions
    basegfx::B2DPolyPolygon Visible; // visible part in page space, 1/100 mm
    bool Rectangle = false;          // the visible part is exactly Source
};

// Returns false when the clips remove the whole image.
bool ofdPlaceTransformedImage(const OfdDrawObject& item, OfdImagePlacement& placement)
{
    const auto& m = item.image_matrix;
    placement.ToPage.set3x2(m.xx * 100, m.xy * 100, m.x0 * 100,
                            m.yx * 100, m.yy * 100, m.y0 * 100);
    if (!placement.ToPage.isInvertible())
        return false;
    auto visible = basegfx::B2DPolyPolygon(
        basegfx::utils::createPolygonFromRect(basegfx::B2DRange(0, 0, 1, 1)));
    visible.transform(placement.ToPage);
    visible = ofdApplyClip(item, std::move(visible));
    if (!visible.count())
        return false;
    basegfx::B2DHomMatrix toImage(placement.ToPage);
    toImage.invert();
    auto source = visible;
    source.transform(toImage);
    auto range = source.getB2DRange();
    range.intersect(basegfx::B2DRange(0, 0, 1, 1));
    if (range.getWidth() <= 0 || range.getHeight() <= 0)
        return false;
    placement.Source = range;
    placement.Visible = std::move(visible);
    // A rectangle in image space is what a source crop can reproduce exactly.
    // getArea returns the sum of the cross products, which is twice the area.
    const double visibleArea = basegfx::utils::getArea(source) * 0.5;
    placement.Rectangle = visibleArea
        >= range.getWidth() * range.getHeight() * 0.999;
    return true;
}

// Draw cannot rotate or shear a bitmap fill, so a transformed image whose
// visible part is not a rectangle in its own coordinates is sampled through
// image_matrix into page space. The raster covers pageRange exactly, which
// makes the stretched bitmap fill of the clipped outline match the reader.
Graphic ofdBakedImage(const Graphic& graphic, const basegfx::B2DHomMatrix& toPage,
                     const basegfx::B2DRange& pageRange)
{
    const Bitmap source = graphic.GetBitmap();
    const Size sourcePixels = source.GetSizePixel();
    if (sourcePixels.Width() < 1 || sourcePixels.Height() < 1
        || pageRange.getWidth() <= 0 || pageRange.getHeight() <= 0)
        return {};
    // Stay at the source resolution and cap the density at 300 dpi, then keep
    // the raster inside a fixed pixel budget so one image cannot exhaust memory.
    const double width100 = std::hypot(toPage.get(0, 0), toPage.get(1, 0));
    const double height100 = std::hypot(toPage.get(0, 1), toPage.get(1, 1));
    double scale = 300.0 / 25.4 / 100.0;
    if (width100 > 0)
        scale = std::min(scale, sourcePixels.Width() / width100);
    if (height100 > 0)
        scale = std::min(scale, sourcePixels.Height() / height100);
    constexpr double maxPixels = 4096.0 * 4096.0;
    double width = std::max(2.0, pageRange.getWidth() * scale);
    double height = std::max(2.0, pageRange.getHeight() * scale);
    if (width * height > maxPixels)
    {
        const double shrink = std::sqrt(maxPixels / (width * height));
        width *= shrink;
        height *= shrink;
    }
    width = std::min(width, 8192.0);
    height = std::min(height, 8192.0);
    if (width < 2.0 || height < 2.0)
        return {};
    basegfx::B2DHomMatrix back; // destination pixel -> source pixel
    back.scale(pageRange.getWidth() / width, pageRange.getHeight() / height);
    back.translate(pageRange.getMinX(), pageRange.getMinY());
    basegfx::B2DHomMatrix toImage(toPage);
    toImage.invert();
    back *= toImage;
    back.scale(sourcePixels.Width(), sourcePixels.Height());
    Bitmap baked = source.TransformBitmap(width, height, back);
    if (baked.IsEmpty())
        return {};
    return Graphic(baked);
}

tools::Rectangle ofdObjectBounds(const OfdDrawObject& item)
{
    return tools::Rectangle(Point(drawUnit(item.bounds.x), drawUnit(item.bounds.y)),
                            Size(drawUnit(item.bounds.width), drawUnit(item.bounds.height)));
}

// ABI 1 reduces a transparent group to a blend mode plus an optional backdrop
// object or bitmap. Draw keeps the mode as a document property and paints the
// backdrop below the image, which is why the image goes last.
rtl::Reference<SdrObject> wrapOfdBlendImage(SdrModel& model, const OfdDrawObject& item,
                                            rtl::Reference<SdrObject> image)
{
    if (item.blend_mode)
    {
        rtl::Reference<SdrObjGroup> group = new SdrObjGroup(model);
        auto& children = *group->GetSubList();
        if (item.blend_source)
        {
            rtl::Reference<SdrObjGroup> paths = new SdrObjGroup(model);
            auto& source = *paths->GetSubList();
            if (importOfdPath(model, source, *item.blend_source))
            {
                if (source.GetObjCount() == 1)
                    children.NbcInsertObject(source.NbcRemoveObject(0).get());
                else if (source.GetObjCount())
                    children.NbcInsertObject(paths.get());
            }
        }
        if (!children.GetObjCount() && item.blend_length)
        {
            SvMemoryStream sourceStream(const_cast<void*>(item.blend_bytes), item.blend_length,
                                        StreamMode::READ);
            Graphic foreground;
            if (!GraphicFilter::GetGraphicFilter().ImportGraphic(foreground, u"object.png",
                                                                sourceStream))
            {
                rtl::Reference<SdrObject> source
                    = new SdrGrafObj(model, foreground, ofdObjectBounds(item));
                children.NbcInsertObject(source.get());
            }
        }
        if (children.GetObjCount() == 1)
        {
            SvXMLAttrContainerItem attributes(SDRATTR_XMLATTRIBUTES);
            attributes.AddAttr(u"loongofd"_ustr, u"urn:loongoffice:ofd:1.0"_ustr,
                               u"ofd-blend-mode"_ustr, OUString::fromUtf8(item.blend_mode));
            image->SetMergedItem(attributes);
            children.NbcInsertObject(image.get());
            return group;
        }
    }
    if (!item.blend_source && !item.blend_length && item.blend_mode)
    {
        SvXMLAttrContainerItem attributes(SDRATTR_XMLATTRIBUTES);
        attributes.AddAttr(u"loongofd"_ustr, u"urn:loongoffice:ofd:1.0"_ustr,
                           u"ofd-blend-mode"_ustr, OUString::fromUtf8(item.blend_mode));
        image->SetMergedItem(attributes);
    }
    return image;
}

int32_t importOfdObject(void* target, const OfdDrawObject* item)
{
    auto& import = *static_cast<OfdPageImport*>(target);
    auto& model = import.Page.getSdrModelFromSdrPage();
    try
    {
        if (item->kind == OFD_DRAW_TEXT)
        {
            import.appendText(*item);
            return 0;
        }
        import.flushText();
        if (item->kind == OFD_DRAW_BEGIN_OBJECT)
        {
            auto& destination = import.destination();
            import.Objects.push_back({destination, destination.GetObjCount(), {}, {}, {}});
            return 0;
        }
        if (item->kind == OFD_DRAW_END_OBJECT)
            return import.finishObject() ? 0 : 1;
        if (item->kind == OFD_DRAW_FONT)
            return activateOfdFont(import, *item) ? 0 : 1;
        if (item->kind == OFD_DRAW_LINK)
        {
            // ABI 1 links carry only page-space bounds, a target kind, a page
            // index and (for external targets) the URI bytes. Embedded actions
            // and fit destinations are not part of this visitor output.
            const OUString text = item->bytes
                ? OUString::fromUtf8(std::string_view(static_cast<const char*>(item->bytes),
                                                      item->length))
                : OUString();
            const bool pageLink = item->destination_type == OFD_LINK_GOTO;
            const int32_t targetPage
                = pageLink && item->target_page >= 0 ? item->target_page : -1;
            import.Metadata.Links.push_back({ofdObjectBounds(*item), text, targetPage, {},
                0, 0, {}, 0, {}});
            return 0;
        }
        if (item->kind == OFD_DRAW_ANNOTATION)
        {
            // The annotation text is not part of ABI 1. Keep the author, dates,
            // type and geometry; appearance objects follow as page content.
            if (!import.Objects.empty())
                import.Objects.back().Comment = import.Metadata.Comments.size();
            import.Metadata.Comments.push_back({{item->bounds.x, item->bounds.y,
                                                 item->bounds.width, item->bounds.height},
                {}, OUString::fromUtf8(item->author), OUString::fromUtf8(item->modified),
                OUString::fromUtf8(item->annotation_type),
                OUString::fromUtf8(item->annotation_subtype)});
            return 0;
        }
        if (item->kind == OFD_DRAW_BEGIN_GROUP)
        {
            import.Groups.emplace_back(new SdrObjGroup(model));
            return 0;
        }
        if (item->kind == OFD_DRAW_END_GROUP)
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
        if (item->kind == OFD_DRAW_PICTURE_CLIP)
        {
            // Normally prepared while the page is parsed; kept for callers that
            // feed the mapping straight from the parser callback.
            import.PictureClip = ofdPictureClip(*item);
            const auto result = import.PictureClip.getB2DRange();
            if (!result.isEmpty() && item->projected_bounds)
                *item->projected_bounds = {result.getMinX() / 100, result.getMinY() / 100,
                    result.getWidth() / 100, result.getHeight() / 100};
            return 0;
        }
        if (item->kind == OFD_DRAW_PATH)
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
            if (item->source_text && *item->source_text && first < destination.GetObjCount())
                destination.GetObj(first)->SetDescription(OUString::fromUtf8(item->source_text));
            return 0;
        }
        if (item->kind == OFD_DRAW_SVG || item->kind == OFD_DRAW_PNG || item->kind == OFD_DRAW_PICTURE_FILL)
        {
            SvMemoryStream stream(const_cast<void*>(item->bytes), item->length, StreamMode::READ);
            Graphic graphic;
            if (GraphicFilter::GetGraphicFilter().ImportGraphic(
                    graphic, item->kind == OFD_DRAW_SVG ? u"object.svg" : u"object.png", stream))
                return 1;
            if (item->kind == OFD_DRAW_PICTURE_FILL)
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
            // ABI 1 sends the complete PNG and the intersected clip geometry.
            if (item->transformed_image)
            {
                // A CTM image fills its unit square, so the drawn area, the
                // clips and the source crop all follow image_matrix instead of
                // bounds. The clips can remove the image completely.
                OfdImagePlacement placement;
                if (!ofdPlaceTransformedImage(*item, placement))
                    return 0;
                rtl::Reference<SdrObject> image;
                if (placement.Rectangle)
                {
                    // The visible part is a rectangle in image space, so it
                    // stays an image: place the object at that part and crop
                    // the source to the same fractions. Both stretch the kept
                    // source region, which is why the geometry has to shrink.
                    basegfx::B2DHomMatrix geometry;
                    geometry.scale(placement.Source.getWidth(), placement.Source.getHeight());
                    geometry.translate(placement.Source.getMinX(), placement.Source.getMinY());
                    geometry = placement.ToPage * geometry;
                    auto pageBounds = basegfx::B2DRange(0, 0, 1, 1);
                    pageBounds.transform(geometry);
                    rtl::Reference<SdrGrafObj> graf = new SdrGrafObj(model, graphic,
                        tools::Rectangle(Point(std::lround(pageBounds.getMinX()),
                                               std::lround(pageBounds.getMinY())),
                            Size(std::max<tools::Long>(1, std::lround(pageBounds.getWidth())),
                                 std::max<tools::Long>(1, std::lround(pageBounds.getHeight())))));
                    graf->TRSetBaseGeometry(geometry, {});
                    const ofd_box crop{placement.Source.getMinX(), placement.Source.getMinY(),
                                       placement.Source.getWidth(), placement.Source.getHeight()};
                    applyOfdSourceCrop(*graf, graphic, crop);
                    if (item->source_text && *item->source_text)
                        graf->SetDescription(OUString::fromUtf8(item->source_text));
                    image = std::move(graf);
                }
                else
                {
                    // The visible part is not a rectangle in image space.
                    // Keep the exact clipped outline and fill it with the
                    // source; a rotated or skewed image cannot be expressed by
                    // a stretched bitmap fill, so its affine transform is baked
                    // into the fill instead.
                    const auto& m = item->image_matrix;
                    Graphic fill;
                    if (!basegfx::fTools::equalZero(m.xy) || !basegfx::fTools::equalZero(m.yx))
                    {
                        fill = ofdBakedImage(graphic, placement.ToPage,
                                             placement.Visible.getB2DRange());
                        if (fill.GetType() == GraphicType::NONE)
                            SAL_INFO("sd.ofd", "OFD clipped transformed image could not be "
                                                "baked; keeping the source rectangle");
                    }
                    if (fill.GetType() == GraphicType::NONE)
                        fill = ofdCropGraphic(graphic, placement.Source.getMinX(),
                                              placement.Source.getMinY(),
                                              placement.Source.getMaxX(),
                                              placement.Source.getMaxY());
                    image = makeOfdBitmapShape(model, std::move(placement.Visible), fill, *item);
                }
                import.destination().NbcInsertObject(
                    wrapOfdBlendImage(model, *item, std::move(image)).get());
                return 0;
            }
            // A non-rectangular clip becomes a bitmap-filled path: Draw has no
            // clip path on an image object, so the visible outline carries the
            // pixels instead. The bitmap fill stretches over the outline
            // bounds, so the source is cropped to the same box.
            if (item->clip_count)
            {
                auto geometry = ofdImageClip(*item);
                if (!geometry.count())
                    return 0;
                const auto visible = geometry.getB2DRange();
                Graphic fill = graphic;
                if (!visible.isEmpty() && item->bounds.width > 0 && item->bounds.height > 0)
                {
                    fill = ofdCropGraphic(graphic,
                        (visible.getMinX() / 100 - item->bounds.x) / item->bounds.width,
                        (visible.getMinY() / 100 - item->bounds.y) / item->bounds.height,
                        (visible.getMaxX() / 100 - item->bounds.x) / item->bounds.width,
                        (visible.getMaxY() / 100 - item->bounds.y) / item->bounds.height);
                }
                import.destination().NbcInsertObject(
                    makeOfdBitmapShape(model, std::move(geometry), fill, *item).get());
                return 0;
            }
            object = new SdrGrafObj(model, graphic, ofdObjectBounds(*item));
            if (item->source_text && *item->source_text)
                object->SetDescription(OUString::fromUtf8(item->source_text));
            ofd_box crop{};
            if (ofdImageCrop(*item, crop))
                applyOfdSourceCrop(*object, graphic, crop);
            object = wrapOfdBlendImage(model, *item, std::move(object));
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
            if (record.Item.kind == OFD_DRAW_FONT && !activateOfdFont(mImport, record.view()))
                return false;
        return true;
    }

    // Maps one record. Time between calls is not part of the contract; callers
    // may pause after every record.
    bool next(OfdDrawRecord& record)
    {
        if (record.Item.kind == OFD_DRAW_PICTURE_CLIP)
        {
            // The projected area was resolved while the page was parsed.
            mImport.PictureClip = record.PictureClip;
            return true;
        }
        if (record.Item.kind == OFD_DRAW_PICTURE_FILL)
            mImport.PictureClip = record.PictureClip;
        if (record.Item.kind == OFD_DRAW_FONT)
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
    // Cross page click actions written by the importer, keyed by the object that
    // carries them, together with the exact action and bookmark the import set.
    // The bookmark property alone cannot tell an imported link from one the user
    // created, so only an object listed here whose current action still equals
    // the recorded one may be repaired when its target page is deleted.
    struct ImportedLinkAction
    {
        // Keeping the object alive after the user deleted it means its
        // address cannot be reused by a new object, which the save barrier
        // would then take for the imported link.
        rtl::Reference<SdrObject> Object;
        css::presentation::ClickAction Action;
        OUString Bookmark;
    };
    std::map<const SdrObject*, ImportedLinkAction> ImportedLinkActions;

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

// Applies link targets and annotations of one OFD page to its Draw page.
// The target page is resolved by stable page identity, so a link stays valid
// while its target page still exists, even when it is still a reader preview or
// when pages were moved around it.
OUString makeOfdDestination(SdDrawDocument& document, const OfdPageMetadata::Link& link,
                            size_t& destinationCount, bool stableAnchor,
                            const std::function<SdPage*(int)>& resolveTarget,
                            struct OfdPageCommit* commit,
                            std::map<int, rtl::Reference<SdrObject>>* reusableAnchors);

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
        // True for a destination inside this document that the importer resolved
        // to a page or object anchor. Only these actions are recorded as
        // imported links and repaired when their target page disappears.
        bool CrossPage;
    };
    void addAction(rtl::Reference<SdrObject> object, bool bookmark, const OUString& url,
                   bool crossPage)
    {
        Actions.push_back({ std::move(object), bookmark, url, crossPage });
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
                if (action.CrossPage)
                {
                    // The link is the importer's own only as long as the action
                    // keeps the value written here. The record also gives the
                    // save barrier the object identity it needs, which a
                    // bookmark name or an object name prefix cannot provide.
                    RecordedActions.push_back(action.Object.get());
                    Context.ImportedLinkActions[action.Object.get()]
                        = { action.Object, css::presentation::ClickAction_BOOKMARK, action.Url };
                }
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
    // Objects whose imported link action this commit recorded, so a rollback can
    // hand the document back without claiming them for the save barrier.
    std::vector<const SdrObject*> RecordedActions;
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
    // Imported link records are bookkeeping as well: the objects they name keep
    // their previous action after the rollback below.
    for (const SdrObject* object : RecordedActions)
        Context.ImportedLinkActions.erase(object);
    RecordedActions.clear();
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
    // The bookmark property of a click action holds the plain page or object
    // name: DrawDocShell::GotoBookmark() resolves it directly and the slideshow
    // compares it with page names, while the dispatcher adds the '#' when it
    // builds the jump URL. The ODG writer turns this name into a same document
    // fragment (xmloff draw:a), so the model keeps the bare name and the stored
    // link still jumps after the document was opened again.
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
            url = name;
        }
        else if (link.Target >= 0)
        {
            url = makeOfdDestination(document, link, context.DestinationCount, false,
                                     context.ResolveTarget, &commit, nullptr);
            if (url.isEmpty())
                continue;
        }
        if (!link.Object || url.isEmpty())
            continue;
        commit.addAction(link.Object, link.Target >= 0 || link.EmbeddedAction, url,
                         link.Target >= 0);
    }
    return true;
}

// Link regions without a source shape are part of the page content, so they are
// created with the other staged objects, before the swap.
void addOfdLinkRegions(OfdImportContext& context, OfdPageMetadata& metadata, SdrPage& staged)
{
    for (auto& link : metadata.Links)
    {
        if (link.Object || (link.Target < 0 && link.Uri.isEmpty() && !link.EmbeddedAction))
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
        if (comment.Text.isEmpty() && comment.Author.isEmpty() && comment.Modified.isEmpty()
            && comment.Type.isEmpty() && comment.Subtype.isEmpty())
            continue;
        auto annotation = page.createAnnotation();
        annotation->setPosition({ comment.Bounds.x, comment.Bounds.y });
        annotation->setSize({ comment.Bounds.width, comment.Bounds.height });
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
        const std::string_view title = item->bytes
            ? std::string_view(static_cast<const char*>(item->bytes), item->length)
            : std::string_view();
        // The navigation visitor reports title bytes, flags = outline depth and
        // the resolved page index. External outline targets and bookmarks are
        // not represented by ABI 1, so only internal page targets survive.
        entries.push_back({OUString::fromUtf8(title), item->flags, false,
            {{}, {}, item->target_page, {}, 0, 0, {}, 0, {}}});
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
                            OfdPageCommit* commit,
                            std::map<int, rtl::Reference<SdrObject>>* reusableAnchors)
{
    // Link targets are resolved by stable page identity: the target page may
    // still show the reader preview while the source page is converted.
    auto* target = resolveTarget ? resolveTarget(link.Target)
                                 : document.GetSdPage(link.Target, PageKind::Standard);
    if (!target)
        return {};
    // A repeated navigation save must not add a second anchor for the same
    // outline target. The anchor of the previous save is reused while it still
    // lives on that page; a deleted or moved page invalidates it, so a bookmark
    // can never end up on a page that merely took over the old position.
    if (reusableAnchors)
    {
        const auto found = reusableAnchors->find(link.Target);
        if (found != reusableAnchors->end() && found->second.is()
            && found->second->getSdrPageFromSdrObject() == target)
            return found->second->GetName();
    }
    OUString url = target->GetName();
    OUString title;
    switch (link.DestinationType)
    {
        case OFD_DEST_XYZ:
            if (link.DestinationFlags)
                title = u"OFD XYZ "_ustr + OUString::number(link.DestinationFlags)
                    + u" "_ustr + OUString::number(link.Zoom);
            break;
        case OFD_DEST_RECTANGLE:
            if (link.DestinationFlags == 15 && link.Destination.width > 0
                && link.Destination.height > 0)
                title = u"OFD FitR"_ustr;
            break;
        case OFD_DEST_PAGE: title = u"OFD Fit"_ustr; break;
        case OFD_DEST_WIDTH: title = u"OFD FitH"_ustr; break;
        case OFD_DEST_HEIGHT: title = u"OFD FitV"_ustr; break;
    }
    // ABI 1 has no fit-destination detail. Still create a stable anchor for an
    // internal page target so cross-page links keep a resolvable bookmark.
    if (title.isEmpty() && (stableAnchor || link.DestinationType == 0))
        title = u"OFD page"_ustr;
    if (!title.isEmpty())
    {
        const auto& dest = link.Destination;
        const tools::Rectangle position(Point(drawUnit(dest.x), drawUnit(dest.y)),
            link.DestinationType == OFD_DEST_RECTANGLE
                ? Size(std::max(1L, drawUnit(dest.width)),
                             std::max(1L, drawUnit(dest.height)))
                      : Size(1, 1));
        rtl::Reference<SdrRectObj> anchor = new SdrRectObj(document, position);
        anchor->SetMergedItem(XLineStyleItem(css::drawing::LineStyle_NONE));
        anchor->SetMergedItem(XFillStyleItem(css::drawing::FillStyle_NONE));
        anchor->SetName(u"OFD destination "_ustr + OUString::number(++destinationCount));
        anchor->SetTitle(title);
        target->NbcInsertObject(anchor.get());
        if (commit)
            commit->noteAnchor(*target, *anchor);
        if (reusableAnchors)
            (*reusableAnchors)[link.Target] = anchor.get();
        url = anchor->GetName();
    }
    return url;
}

// A page that is deleted takes its destination anchors with it, but the pages
// that link to it keep the ClickAction and Bookmark that were written when they
// were converted. Every imported cross page link is resolved again before the
// document is written: one whose target page is gone loses only the action, the
// link area itself stays, so a saved link cannot jump to whichever page took
// over the position of the deleted target. A target that was only moved still
// resolves by name, so its jump follows the original page.
//
// The repair is limited to what the OFD importer wrote. OfdImportContext keeps
// the object and the exact action of every imported cross page link, and only an
// object whose current action still equals that record is touched. A bookmark
// the user created, or one the user re-set on an imported link area, therefore
// survives even though its target name does not resolve either; neither a
// BOOKMARK action alone nor an unresolvable name nor an object name prefix can
// prove where the action came from.
bool clearDanglingOfdLinks(OfdImportContext& context)
{
    SdDrawDocument& document = context.Document;
    bool repaired = false;
    const sal_uInt16 pageCount = document.GetSdPageCount(PageKind::Standard);
    for (sal_uInt16 pageIndex = 0; pageIndex < pageCount; ++pageIndex)
    {
        SdPage* page = document.GetSdPage(pageIndex, PageKind::Standard);
        if (!page)
            continue;
        for (sal_uInt32 objectIndex = 0; objectIndex < page->GetObjCount(); ++objectIndex)
        {
            SdrObject* object = page->GetObj(objectIndex);
            if (!object)
                continue;
            const auto imported = context.ImportedLinkActions.find(object);
            if (imported == context.ImportedLinkActions.end())
                continue;
            css::uno::Reference<css::beans::XPropertySet> properties(
                object->getUnoShape(), css::uno::UNO_QUERY);
            if (!properties.is())
                continue;
            try
            {
                // An action the user changed is no longer the imported one, no
                // matter whether its target resolves.
                css::presentation::ClickAction action = css::presentation::ClickAction_NONE;
                if (!(properties->getPropertyValue(u"OnClick"_ustr) >>= action)
                    || action != imported->second.Action)
                    continue;
                OUString bookmark;
                if (!(properties->getPropertyValue(u"Bookmark"_ustr) >>= bookmark)
                    || bookmark != imported->second.Bookmark)
                    continue;
                // The same order the jump uses: a page name first, then an object
                // name. A page name may carry a leading '#'.
                const OUString name = bookmark.startsWith("#") ? bookmark.copy(1) : bookmark;
                bool resolvable = false;
                for (sal_uInt16 index = 0; index < pageCount && !resolvable; ++index)
                {
                    const SdPage* pageNamed = document.GetSdPage(index, PageKind::Standard);
                    resolvable = pageNamed && pageNamed->GetName() == name;
                }
                if (!resolvable)
                    resolvable = document.GetObj(name) != nullptr;
                if (resolvable)
                    continue;
                // Clearing the bookmark first, then the action, is what the action
                // dialog does when the user removes a link.
                properties->setPropertyValue(u"Bookmark"_ustr, css::uno::Any(OUString()));
                properties->setPropertyValue(
                    u"OnClick"_ustr, css::uno::Any(css::presentation::ClickAction_NONE));
                repaired = true;
                SAL_INFO("sd.ofd", "ofd-link-repair page="
                                        << pageIndex + 1 << " bookmark=" << bookmark);
            }
            catch (const css::uno::Exception& error)
            {
                SAL_WARN("sd.ofd", "OFD link repair failed: " << error.Message);
            }
        }
    }
    return repaired;
}

// Writes the outline of the source OFD as a user defined document property. A
// session may be stored more than once, so the write has to be repeatable: the
// property is updated when it already exists instead of being added again, and
// `reusableAnchors` keeps the destination anchors stable across saves.
void saveOfdNavigation(SdDrawDocument& document, const std::vector<OfdNavigationEntry>& entries,
                       size_t& destinationCount,
                       const std::function<SdPage*(int)>& resolveTarget,
                       std::map<int, rtl::Reference<SdrObject>>* reusableAnchors)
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
            // A target whose page was deleted yields no anchor. The entry keeps
            // its title but gets no bookmark, so the navigator cannot jump to
            // whichever page moved into the deleted page's position.
            if (entry.Link.Target >= 0)
                json.put("target", makeOfdDestination(document, entry.Link, destinationCount, true,
                                                      resolveTarget, nullptr, reusableAnchors));
            else if (!entry.Link.Uri.isEmpty())
                json.put("uri", entry.Link.Uri);
        }
    }
    const css::uno::Any value(
        OStringToOUString(json.finishAndGetAsOString(), RTL_TEXTENCODING_UTF8));
    auto container = document.GetDocSh()->getDocProperties()->getUserDefinedProperties();
    css::uno::Reference<css::beans::XPropertySet> properties(container, css::uno::UNO_QUERY);
    if (!properties.is())
        return;
    if (properties->getPropertySetInfo()->hasPropertyByName(sd::OFD_NAVIGATION_PROPERTY))
        properties->setPropertyValue(sd::OFD_NAVIGATION_PROPERTY, value);
    else
        container->addProperty(sd::OFD_NAVIGATION_PROPERTY,
                               css::beans::PropertyAttribute::REMOVABLE, value);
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
    // A full import starts from an empty document, so there is nothing to
    // reuse: every outline anchor is created by this import.
    saveOfdNavigation(document, navigation, context.DestinationCount, context.ResolveTarget,
                      nullptr);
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
    // One page of the OFD reader source. The Draw page that was imported for it
    // keeps the link target identity, so a duplicate of that page converts from
    // the same source page without inheriting cross page link targets.
    struct Source
    {
        Size PageSize;
        sal_uInt64 TargetId = 0;
    };
    // The deferred conversion state of one Draw page, keyed by its stable page
    // identity. A page that is duplicated from an unconverted page is registered
    // on first use: it shares the OFD source page of the original and converts
    // on its own.
    struct PageState
    {
        int Index = -1;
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
        // The OFD source page provides the content, the stable Draw page identity
        // decides which page is written. Keeping both apart lets the original
        // page and a duplicate of it convert independently.
        int Index = -1;
        sal_uInt64 PageId = 0;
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
    std::vector<Source> Sources;
    // Deferred state per Draw page, keyed by SdrPage::GetUniqueID().
    std::map<sal_uInt64, PageState> Pages;
    // Identity of the reader source whose previews this session converts.
    const void* SourceId = nullptr;
    OfdImportContext Context;
    bool LayoutReady = false;
    bool EditMode = false;
    // Parse priority of the OFD page whose data the worker should look at first.
    std::atomic<int> Focus{ -1 };
    // Draw page of the last explicit request, the target of the next build.
    sal_uInt64 FocusPage = 0;
    std::map<SdrView*, Gate> Gates;
    std::unique_ptr<Build> Current;
    // Outline destination anchors per OFD page index, so a second save reuses
    // the anchors of the first one instead of stacking hidden objects.
    std::map<int, rtl::Reference<SdrObject>> NavigationAnchors;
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
        Sources.reserve(count);
        for (sal_uInt16 i = 0; i < count; ++i)
        {
            auto* page = Doc.GetSdPage(i, PageKind::Standard);
            if (!page)
                continue;
            Sources.push_back({ page->GetSize(), page->GetUniqueID() });
            // Every preview of one import shares the source identity, which is
            // how a duplicated page is recognised later.
            if (!SourceId)
                SourceId = sd::GetOfdPagePreview(*page).Source;
        }
        for (sal_uInt16 i = 0; i < count; ++i)
        {
            auto* page = Doc.GetSdPage(i, PageKind::Standard);
            if (!page)
                continue;
            PageState state;
            state.Index = int(i);
            if (auto preview = previewOf(*page))
                state.Preview = preview.Object;
            else
                state.Prepared = true;
            Pages.emplace(page->GetUniqueID(), std::move(state));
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
            if (Stop || index < 0 || size_t(index) >= Sources.size())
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

    void setGate(sal_uInt64 pageId, OfdFastDocument::EditState state)
    {
        for (auto& [view, gate] : Gates)
        {
            auto* pageView = view->GetSdrPageView();
            if (!pageView || pageView->GetPage()->IsMasterPage())
                continue;
            if (pageView->GetPage()->GetUniqueID() == pageId)
                updateGate(*view, state);
        }
    }

    void cancelBuild()
    {
        if (!Current)
            return;
        const sal_uInt64 pageId = Current->PageId;
        Current.reset();
        Batch.Stop();
        setGate(pageId, OfdFastDocument::EditState::Ready);
    }

    void failBuild()
    {
        const sal_uInt64 pageId = Current ? Current->PageId : 0;
        Current.reset();
        Batch.Stop();
        if (pageId)
        {
            if (auto* state = findPage(pageId))
                state->Failed = true;
            setGate(pageId, OfdFastDocument::EditState::Failed);
        }
    }

    // Starts the conversion of one Draw page from its OFD source page.
    void startBuild(sal_uInt64 pageId, int index, std::shared_ptr<OfdPageData> data, bool force,
                    bool synchronous)
    {
        if (!pageById(pageId) || index < 0 || size_t(index) >= Sources.size())
            return;
        auto build = std::make_unique<Build>();
        build->Index = index;
        build->PageId = pageId;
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
        setGate(pageId, OfdFastDocument::EditState::Preparing);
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
        auto* page = pageById(build.PageId);
        if (!page)
        {
            SAL_WARN("sd.ofd", "OFD page conversion discarded, page " << build.Index + 1
                                                                    << " no longer exists");
            return false;
        }
        auto* state = findPage(build.PageId);
        if (!state)
            return false;
        auto& entry = *state;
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
            // The first remaining page of the source document defines the
            // default master page. If the user deleted it, the page being
            // converted does.
            Size layoutSize = Sources[build.Index].PageSize;
            for (size_t index = 0; index < Sources.size(); ++index)
                if (sourceInUse(int(index)))
                {
                    layoutSize = Sources[index].PageSize;
                    break;
                }
            if (!Context.initLayout(layoutSize))
                return false;
            LayoutReady = true;
        }
        const int faultPage = FailPage;
        if (!applyOfdPageCommit(Context, build.Index, Sources[build.Index].PageSize, *page,
                                *build.Staged, *build.Metadata, preview,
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
            if (auto* state = findPage(build->PageId))
                state->Failed = true;
            setGate(build->PageId, OfdFastDocument::EditState::Failed);
            return false;
        }
        setGate(build->PageId, OfdFastDocument::EditState::Ready);
        return true;
    }

    void processDelivery()
    {
        if (!EditMode || !Doc.GetDocSh())
            return;
        const sal_uInt64 pageId = FocusPage;
        auto* state = pageId ? findPage(pageId) : nullptr;
        if (!state || state->Prepared || state->Failed)
            return;
        const int index = state->Index;
        if (Current)
        {
            // The data of the new current page is ready, so an older conversion
            // must not hold it back.
            if (Current->PageId == pageId || !hasParsed(index))
                return;
            cancelBuild();
        }
        if (auto data = takeParsed(index))
            startBuild(pageId, index, std::move(data), false, false);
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
        FocusPage = 0;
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

    // The Draw page with this stable identity, or nullptr when it was deleted.
    SdPage* pageById(sal_uInt64 id) const
    {
        const sal_uInt16 count = Doc.GetSdPageCount(PageKind::Standard);
        for (sal_uInt16 position = 0; position < count; ++position)
        {
            auto* page = Doc.GetSdPage(position, PageKind::Standard);
            if (page && page->GetUniqueID() == id)
                return page;
        }
        return nullptr;
    }

    // Every conversion is bound to one Draw page and the OFD page it came from;
    // the page is found through its stable identity. Adding, deleting or moving
    // pages therefore never re-binds a preview to a page that only took over the
    // old position.
    //
    // A link or outline target resolves to the page imported for the OFD page,
    // never to a duplicate: when the target page is deleted the target stays
    // unresolved instead of jumping to a copy that shares the source page.
    SdPage* pageOf(int index) const
    {
        if (index < 0 || size_t(index) >= Sources.size())
            return nullptr;
        return pageById(Sources[index].TargetId);
    }

    // A page that was duplicated from an unconverted page keeps its OFD source
    // page in the preview object. Registering it here gives the copy its own
    // conversion state, so both pages convert independently from that source.
    PageState* stateOf(SdrPage& page)
    {
        const sal_uInt64 id = page.GetUniqueID();
        auto found = Pages.find(id);
        if (found != Pages.end())
            return &found->second;
        const auto preview = previewOf(page);
        if (!preview)
            return nullptr;
        PageState state;
        state.Index = preview.Index;
        state.Preview = preview.Object;
        auto inserted = Pages.emplace(id, std::move(state)).first;
        SAL_INFO("sd.ofd", "ofd-edit-register ofd_page="
                                << preview.Index + 1 << " draw_page="
                                << (page.GetPageNum() + 1) / 2);
        return &inserted->second;
    }

    // Reader preview located by previewOf(). The validity convention is
    // Object != nullptr: when the object exists, Index is the OFD source page of
    // the preview, otherwise Index is -1 and the value is empty.
    struct PreviewRef
    {
        SdrObject* Object = nullptr;
        int Index = -1;

        explicit operator bool() const { return Object != nullptr; }
    };

    // Reader preview of this session's source. A preview pasted from another
    // document has a different source identity and is not converted here.
    PreviewRef previewOf(SdrPage& page) const
    {
        const auto preview = sd::GetOfdPagePreview(page);
        if (!preview.Object || preview.Source != SourceId || preview.Index < 0
            || size_t(preview.Index) >= Sources.size())
            return {};
        return { preview.Object, preview.Index };
    }

    PageState* findPage(sal_uInt64 id)
    {
        auto found = Pages.find(id);
        return found == Pages.end() ? nullptr : &found->second;
    }

    // True while a page of the document still shows the content of this OFD
    // source page, in its original page or in a duplicate of it.
    bool sourceInUse(int index) const
    {
        for (const auto& [id, state] : Pages)
            if (state.Index == index && pageById(id))
                return true;
        return false;
    }

    // Counts the pages of the current document that still show the reader
    // preview, in their current Draw order. A duplicate of an unconverted page
    // is registered while counting, so it is part of the save progress.
    sal_uInt16 pendingPageCount()
    {
        sal_uInt16 pending = 0;
        const sal_uInt16 count = Doc.GetSdPageCount(PageKind::Standard);
        for (sal_uInt16 position = 0; position < count; ++position)
        {
            auto* page = Doc.GetSdPage(position, PageKind::Standard);
            const auto* state = page ? stateOf(*page) : nullptr;
            if (state && !state->Prepared)
                ++pending;
        }
        return pending;
    }

    SdPage* resolvePage(int index) const { return pageOf(index); }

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

    bool buildPageNow(sal_uInt64 pageId, int index, std::shared_ptr<OfdPageData> data)
    {
        startBuild(pageId, index, std::move(data), true, true);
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
        const auto* state = findPage(pageId);
        return state && state->Prepared;
    }

    bool saveNavigation()
    {
        // Links written by earlier conversions are repaired before the document is
        // written: a target page may have been deleted since then.
        clearDanglingOfdLinks(Context);
        OfdEditSource source;
        if (!source.open(Path))
            return false;
        std::vector<OfdNavigationEntry> navigation;
        if (!source.visitNavigation(collectOfdNavigation, &navigation))
            return false;
        saveOfdNavigation(Doc, navigation, Context.DestinationCount, Context.ResolveTarget,
                          &NavigationAnchors);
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
    if (!pageView || pageView->GetPage()->IsMasterPage() || !impl.EditMode)
    {
        impl.updateGate(view, EditState::Ready);
        return;
    }
    SdrPage* page = pageView->GetPage();
    // The view reports a Draw page. The OFD source page is taken from the reader
    // preview of that very page, so a page duplicated from an unconverted page
    // converts on demand just like the original, and reordered pages keep their
    // pending preview.
    auto* state = impl.stateOf(*page);
    if (!state)
    {
        impl.updateGate(view, EditState::Ready);
        return;
    }
    const sal_uInt64 pageId = page->GetUniqueID();
    const int index = state->Index;
    impl.FocusPage = pageId;
    if (state->Prepared)
    {
        impl.updateGate(view, EditState::Ready);
        return;
    }
    // An explicit request for this page is the retry entry after a failure.
    state->Failed = false;
    if (!state->RequestPending)
    {
        state->RequestPending = true;
        state->Requested = OfdClock::now();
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
    // The document is written in its current Draw page order. A deleted OFD page
    // is gone and a page the user added has no pending OFD content, so the page
    // count no longer has to match the import; every preview page that still
    // exists is converted here, including a duplicate of an unconverted page.
    const sal_uInt16 pending = impl.pendingPageCount();
    if (!pending)
        return true;
    const sal_uInt16 count = impl.Doc.GetSdPageCount(PageKind::Standard);
    std::unique_ptr<SfxProgress> progress;
    if (!Application::IsHeadlessModeEnabled() && pending > 1)
        progress = std::make_unique<SfxProgress>(impl.Doc.GetDocSh(),
                                                 SdResId(STR_OFD_EXPORT_PREPARING), pending);
    sal_uInt16 converted = 0;
    for (sal_uInt16 position = 0; position < count; ++position)
    {
        auto* page = impl.Doc.GetSdPage(position, PageKind::Standard);
        auto* state = page ? impl.stateOf(*page) : nullptr;
        if (!state || state->Prepared)
            continue;
        const sal_uInt64 pageId = page->GetUniqueID();
        const int index = state->Index;
        auto data = impl.waitForPage(index, progress.get());
        if (!data || !impl.buildPageNow(pageId, index, std::move(data)))
        {
            SAL_WARN("sd.ofd", "OFD page conversion for saving failed on page "
                                    << position + 1 << " (OFD page " << index + 1 << ")");
            return false;
        }
        ++converted;
        if (progress)
        {
            progress->SetState(converted);
            SfxProgress::Reschedule();
        }
    }
    return true;
}

bool OfdFastDocument::HasPendingPages() const { return GetPendingPageCount() != 0; }

sal_uInt16 OfdFastDocument::GetPendingPageCount() const
{
    // A page the user deleted is not pending any more: its preview is dropped
    // with the page and nothing has to be materialized for it.
    return m_impl->pendingPageCount();
}

}
