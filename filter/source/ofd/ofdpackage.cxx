/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include <filter/ofd/OfdPackage.hxx>

#include <comphelper/processfactory.hxx>
#include <osl/file.hxx>
#include <osl/process.h>
#include <rtl/digest.h>
#include <rtl/math.hxx>
#include <sal/log.hxx>
#include <tools/stream.hxx>

#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace filter::ofd
{
namespace
{
constexpr std::string_view constNamespace = "http://www.ofdspec.org/2016";

sal_Int32 nextId(sal_Int32& rMaxUnitID) { return ++rMaxUnitID; }

void appendId(std::string& rTarget, sal_Int32 nId)
{
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "%d", nId);
    rTarget += buffer;
}

std::string_view capName(LineCap eCap)
{
    switch (eCap)
    {
        case LineCap::Round:
            return "Round";
        case LineCap::Square:
            return "Square";
        case LineCap::Butt:
            break;
    }
    return "Butt";
}

std::string_view joinName(LineJoin eJoin)
{
    switch (eJoin)
    {
        case LineJoin::Round:
            return "Round";
        case LineJoin::Bevel:
            return "Bevel";
        case LineJoin::Miter:
            break;
    }
    return "Miter";
}

/// CRC-32 as required by the ZIP container.
sal_uInt32 crc32Of(const sal_uInt8* pData, size_t nLength)
{
    static std::array<sal_uInt32, 256> const s_table = [] {
        std::array<sal_uInt32, 256> table{};
        for (sal_uInt32 i = 0; i < 256; ++i)
        {
            sal_uInt32 value = i;
            for (int bit = 0; bit < 8; ++bit)
                value = (value & 1) ? (0xedb88320u ^ (value >> 1)) : (value >> 1);
            table[i] = value;
        }
        return table;
    }();
    sal_uInt32 crc = 0xffffffffu;
    for (size_t i = 0; i < nLength; ++i)
        crc = s_table[(crc ^ pData[i]) & 0xff] ^ (crc >> 8);
    return crc ^ 0xffffffffu;
}

std::vector<sal_uInt8> deflateBytes(const sal_uInt8* pData, size_t nLength)
{
    z_stream stream{};
    if (deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8,
                     Z_DEFAULT_STRATEGY)
        != Z_OK)
        return {};
    std::vector<sal_uInt8> result;
    result.resize(deflateBound(&stream, nLength));
    stream.next_in = const_cast<sal_uInt8*>(pData);
    stream.avail_in = nLength;
    stream.next_out = result.data();
    stream.avail_out = result.size();
    const int status = deflate(&stream, Z_FINISH);
    const size_t produced = result.size() - stream.avail_out;
    deflateEnd(&stream);
    if (status != Z_STREAM_END)
        return {};
    result.resize(produced);
    return result;
}

void writeLe16(SvStream& rStream, sal_uInt16 nValue) { rStream.WriteUInt16(nValue); }
void writeLe32(SvStream& rStream, sal_uInt32 nValue) { rStream.WriteUInt32(nValue); }

struct ZipEntryData
{
    std::string name;
    std::vector<sal_uInt8> stored;
    std::vector<sal_uInt8> compressed;
    bool deflate = true;
    sal_uInt32 crc = 0;
    sal_uInt32 offset = 0;
};

/// Minimal ZIP writer; OFD only needs stored and deflated entries.
class ZipWriter
{
public:
    explicit ZipWriter(SvStream& rStream)
        : m_stream(rStream)
    {
    }

    void add(const std::string_view rName, std::vector<sal_uInt8>&& rData, bool bDeflate)
    {
        ZipEntryData entry;
        entry.name = std::string(rName);
        entry.deflate = bDeflate;
        entry.crc = crc32Of(rData.data(), rData.size());
        entry.stored = std::move(rData);
        if (bDeflate)
        {
            entry.compressed = deflateBytes(entry.stored.data(), entry.stored.size());
            if (entry.compressed.empty() || entry.compressed.size() >= entry.stored.size())
            {
                entry.compressed.clear();
                entry.deflate = false;
            }
        }
        m_entries.push_back(std::move(entry));
    }

    bool finish()
    {
        for (auto& entry : m_entries)
        {
            entry.offset = m_stream.Tell();
            const auto& data = entry.deflate ? entry.compressed : entry.stored;
            writeLe32(m_stream, 0x04034b50);
            writeLe16(m_stream, 20);
            writeLe16(m_stream, 0);
            writeLe16(m_stream, entry.deflate ? 8 : 0);
            writeLe16(m_stream, 0);
            writeLe16(m_stream, 0x21); // 1980-01-01
            writeLe32(m_stream, entry.crc);
            writeLe32(m_stream, data.size());
            writeLe32(m_stream, entry.stored.size());
            writeLe16(m_stream, entry.name.size());
            writeLe16(m_stream, 0);
            if (!entry.name.empty())
                m_stream.WriteBytes(entry.name.data(), entry.name.size());
            if (!data.empty())
                m_stream.WriteBytes(data.data(), data.size());
        }
        const sal_uInt32 directoryOffset = m_stream.Tell();
        for (const auto& entry : m_entries)
        {
            const auto& data = entry.deflate ? entry.compressed : entry.stored;
            writeLe32(m_stream, 0x02014b50);
            writeLe16(m_stream, 20);
            writeLe16(m_stream, 20);
            writeLe16(m_stream, 0);
            writeLe16(m_stream, entry.deflate ? 8 : 0);
            writeLe16(m_stream, 0);
            writeLe16(m_stream, 0x21);
            writeLe32(m_stream, entry.crc);
            writeLe32(m_stream, data.size());
            writeLe32(m_stream, entry.stored.size());
            writeLe16(m_stream, entry.name.size());
            writeLe16(m_stream, 0);
            writeLe16(m_stream, 0);
            writeLe16(m_stream, 0);
            writeLe16(m_stream, 0);
            writeLe32(m_stream, 0);
            writeLe32(m_stream, entry.offset);
            m_stream.WriteBytes(entry.name.data(), entry.name.size());
        }
        const sal_uInt32 directorySize = m_stream.Tell() - directoryOffset;
        writeLe32(m_stream, 0x06054b50);
        writeLe16(m_stream, 0);
        writeLe16(m_stream, 0);
        writeLe16(m_stream, m_entries.size());
        writeLe16(m_stream, m_entries.size());
        writeLe32(m_stream, directorySize);
        writeLe32(m_stream, directoryOffset);
        writeLe16(m_stream, 0);
        m_stream.Flush();
        return !m_stream.GetError();
    }

private:
    SvStream& m_stream;
    std::vector<ZipEntryData> m_entries;
};

std::vector<sal_uInt8> toBytes(std::string_view rText)
{
    return std::vector<sal_uInt8>(rText.begin(), rText.end());
}

struct PageContent
{
    double width = 0.0;
    double height = 0.0;
    std::string objects;
    sal_Int32 id = 0;
};

struct FontKey
{
    OUString family;
    bool bold = false;
    bool italic = false;
    bool operator<(const FontKey& rOther) const
    {
        if (family != rOther.family)
            return family < rOther.family;
        if (bold != rOther.bold)
            return bold < rOther.bold;
        return italic < rOther.italic;
    }
};

struct ImageKey
{
    sal_uInt64 hash = 0;
    OUString extension;
    bool operator<(const ImageKey& rOther) const
    {
        if (hash != rOther.hash)
            return hash < rOther.hash;
        return extension < rOther.extension;
    }
};

sal_uInt64 hashBytes(const std::vector<sal_uInt8>& rBytes)
{
    sal_uInt64 hash = 1469598103934665603ull;
    for (const auto byte : rBytes)
    {
        hash ^= byte;
        hash *= 1099511628211ull;
    }
    hash ^= rBytes.size();
    return hash;
}
}

struct Package::Impl
{
    sal_Int32 maxUnitID = 0;
    sal_Int32 colorSpaceId = 0;
    std::optional<PageContent> page;
    std::vector<PageContent> pages;
    std::map<FontKey, sal_Int32> fonts;
    struct Image
    {
        sal_Int32 id = 0;
        std::string name;
        std::vector<sal_uInt8> data;
        bool deflate = false;
    };
    std::map<ImageKey, Image> images;
    std::vector<Warning> warnings;
    /// DocInfo of OFD.xml; an empty value is not written.
    OUString title;
    OUString creator;
    OUString author;
    OUString subject;
    OUString keywords;
    bool failStoreForTest = false;

    sal_Int32 fontId(const TextRun& rRun)
    {
        // PublicRes.xml with an empty FontName makes readers choose a font of
        // their own.  The mapper resolves the family of every run, so this only
        // catches a caller that passes an unnamed font: the same generic family
        // then stands in, and all such runs share one font entry.
        const OUString aFamily
            = rRun.familyName.trim().isEmpty() ? OUString(fallbackFontFamily)
                                               : rRun.familyName;
        FontKey key{ aFamily, rRun.bold, rRun.italic };
        if (auto it = fonts.find(key); it != fonts.end())
            return it->second;
        const sal_Int32 id = nextId(maxUnitID);
        fonts.emplace(std::move(key), id);
        return id;
    }

    sal_Int32 imageId(const ImageObject& rObject)
    {
        ImageKey key{ hashBytes(rObject.data), rObject.extension };
        if (auto it = images.find(key); it != images.end() && it->second.data == rObject.data)
            return it->second.id;
        Image image;
        image.id = nextId(maxUnitID);
        image.data = rObject.data;
        image.deflate = false;
        image.name = "Res/image_" + std::to_string(images.size());
        if (!rObject.extension.isEmpty())
            image.name += std::string(".")
                         + OUStringToOString(rObject.extension, RTL_TEXTENCODING_UTF8).getStr();
        const sal_Int32 id = image.id;
        images.emplace(key, std::move(image));
        return id;
    }

    std::string& objects()
    {
        if (!page)
        {
            PageContent started;
            started.id = 0;
            page = std::move(started);
        }
        return page->objects;
    }
};

Package::Package()
    : m_impl(std::make_unique<Impl>())
{
    // Unit identifiers start at 1; 0 is not a valid OFD identifier.
    m_impl->colorSpaceId = nextId(m_impl->maxUnitID);
}

Package::~Package() = default;

// A property that only holds whitespace counts as unset: it must not become an
// empty element in OFD.xml, so the value is trimmed when it arrives.
void Package::setTitle(const OUString& rTitle) { m_impl->title = rTitle.trim(); }
void Package::setCreator(const OUString& rCreator) { m_impl->creator = rCreator.trim(); }
void Package::setAuthor(const OUString& rAuthor) { m_impl->author = rAuthor.trim(); }
void Package::setSubject(const OUString& rSubject) { m_impl->subject = rSubject.trim(); }
void Package::setKeywords(const OUString& rKeywords) { m_impl->keywords = rKeywords.trim(); }

void Package::startPage(double widthMM, double heightMM)
{
    m_impl->page.emplace();
    m_impl->page->width = widthMM;
    m_impl->page->height = heightMM;
    m_impl->page->id = nextId(m_impl->maxUnitID);
}

void Package::endPage()
{
    if (m_impl->page)
        m_impl->pages.push_back(std::move(*m_impl->page));
    m_impl->page.reset();
}

sal_Int32 Package::getPageCount() const { return m_impl->pages.size() + (m_impl->page ? 1 : 0); }

void Package::addWarning(sal_Int32 nPage, std::u16string_view rKind, const OUString& rDetail)
{
    m_impl->warnings.push_back({ nPage, OUString(rKind), rDetail });
}

std::vector<Package::Warning>& Package::getWarnings() { return m_impl->warnings; }

void Package::failNextStoreForTest() { m_impl->failStoreForTest = true; }

namespace
{
void appendColor(std::string& rTarget, std::string_view rElement, const Color& rColor,
                 sal_Int32 nColorSpaceId)
{
    if (!rColor.visible)
        return;
    rTarget += "<ofd:";
    rTarget += rElement;
    rTarget += " ColorSpace=\"";
    appendId(rTarget, nColorSpaceId);
    rTarget += "\" Value=\"";
    rTarget += formatNumber(std::round(rColor.rgb.r * 255.0), 0);
    rTarget += " ";
    rTarget += formatNumber(std::round(rColor.rgb.g * 255.0), 0);
    rTarget += " ";
    rTarget += formatNumber(std::round(rColor.rgb.b * 255.0), 0);
    const double alpha = std::clamp(rColor.alpha, 0.0, 1.0);
    if (alpha < 1.0)
    {
        rTarget += "\" Alpha=\"";
        rTarget += formatNumber(std::round(alpha * 255.0), 0);
    }
    rTarget += "\"/>";
}

void appendBoundary(std::string& rTarget, const Placement& rPlacement)
{
    rTarget += "\" Boundary=\"";
    rTarget += formatNumber(rPlacement.x, 4);
    rTarget += " ";
    rTarget += formatNumber(rPlacement.y, 4);
    rTarget += " ";
    rTarget += formatNumber(std::max(0.0, rPlacement.width), 4);
    rTarget += " ";
    rTarget += formatNumber(std::max(0.0, rPlacement.height), 4);
    rTarget += "\"";
    const auto& rCtm = rPlacement.ctm;
    const bool identity = rCtm[0] == 1.0 && rCtm[1] == 0.0 && rCtm[2] == 0.0
                          && rCtm[3] == 1.0 && rCtm[4] == 0.0 && rCtm[5] == 0.0;
    if (!identity)
    {
        rTarget += " CTM=\"";
        for (int i = 0; i < 6; ++i)
        {
            if (i)
                rTarget += " ";
            rTarget += formatNumber(rCtm[i], 6);
        }
        rTarget += "\"";
    }
}

void appendCommands(std::string& rTarget, const std::vector<PathCommand>& rCommands)
{
    for (const auto& command : rCommands)
    {
        if (!rTarget.empty())
            rTarget += " ";
        rTarget += command.op;
        int count = 2;
        switch (command.op)
        {
            case 'M':
            case 'L':
                count = 2;
                break;
            case 'Q':
                count = 4;
                break;
            case 'B':
                count = 6;
                break;
            case 'A':
                count = 7;
                break;
            case 'C':
            case 'Z':
                count = 0;
                break;
            default:
                count = 2;
                break;
        }
        for (int i = 0; i < count; ++i)
        {
            rTarget += " ";
            rTarget += formatNumber(command.points[i], 4);
        }
    }
}

void appendClips(std::string& rTarget, const std::vector<ClipPath>& rClips,
                 const Placement& rPlacement)
{
    if (rClips.empty())
        return;
    rTarget += "<ofd:Clips>";
    for (const auto& clip : rClips)
    {
        rTarget += "<ofd:Clip><ofd:Area><ofd:Path";
        if (clip.evenOdd)
            rTarget += " Rule=\"Even-Odd\"";
        rTarget += " Boundary=\"0 0 ";
        rTarget += formatNumber(std::max(0.0, rPlacement.width), 4);
        rTarget += " ";
        rTarget += formatNumber(std::max(0.0, rPlacement.height), 4);
        rTarget += "\"><ofd:AbbreviatedData>";
        appendCommands(rTarget, clip.commands);
        rTarget += "</ofd:AbbreviatedData></ofd:Path></ofd:Area></ofd:Clip>";
    }
    rTarget += "</ofd:Clips>";
}

void appendGradient(std::string& rTarget, const Gradient& rGradient, sal_Int32 nColorSpaceId)
{
    rTarget += rGradient.kind == Gradient::Kind::Radial ? "<ofd:RadialShd" : "<ofd:AxialShd";
    rTarget += " StartPoint=\"";
    rTarget += formatNumber(rGradient.startX, 4);
    rTarget += " ";
    rTarget += formatNumber(rGradient.startY, 4);
    rTarget += "\" EndPoint=\"";
    rTarget += formatNumber(rGradient.endX, 4);
    rTarget += " ";
    rTarget += formatNumber(rGradient.endY, 4);
    rTarget += "\"";
    if (rGradient.kind == Gradient::Kind::Radial)
    {
        rTarget += " StartRadius=\"";
        rTarget += formatNumber(rGradient.startRadius, 4);
        rTarget += "\" EndRadius=\"";
        rTarget += formatNumber(rGradient.endRadius, 4);
        rTarget += "\"";
    }
    if (rGradient.extendStart)
        rTarget += " Extend=\"1\"";
    else if (rGradient.extendEnd)
        rTarget += " Extend=\"2\"";
    else
        rTarget += " Extend=\"3\"";
    rTarget += ">";
    for (const auto& stop : rGradient.stops)
    {
        rTarget += "<ofd:SegmentPosition>";
        if (stop.color.r != 0.0 || stop.color.g != 0.0 || stop.color.b != 0.0)
        {
            rTarget += "<ofd:Color ColorSpace=\"";
            appendId(rTarget, nColorSpaceId);
            rTarget += "\" Value=\"";
            rTarget += formatNumber(std::round(stop.color.r * 255.0), 0);
            rTarget += " ";
            rTarget += formatNumber(std::round(stop.color.g * 255.0), 0);
            rTarget += " ";
            rTarget += formatNumber(std::round(stop.color.b * 255.0), 0);
            rTarget += "\"";
            if (stop.alpha < 1.0)
            {
                rTarget += " Alpha=\"";
                rTarget += formatNumber(std::round(stop.alpha * 255.0), 0);
                rTarget += "\"";
            }
            rTarget += "/>";
        }
        rTarget += "<ofd:Point>";
        rTarget += formatNumber(std::clamp(stop.offset, 0.0, 1.0), 6);
        rTarget += "</ofd:Point></ofd:SegmentPosition>";
    }
    rTarget += rGradient.kind == Gradient::Kind::Radial ? "</ofd:RadialShd>" : "</ofd:AxialShd>";
}
}

void Package::addText(const TextObject& rObject)
{
    std::string& rOut = m_impl->objects();
    rOut += "<ofd:TextObject ID=\"";
    appendId(rOut, nextId(m_impl->maxUnitID));
    appendBoundary(rOut, rObject.placement);
    const TextRun& rRun = rObject.run;
    rOut += " Font=\"";
    appendId(rOut, m_impl->fontId(rRun));
    rOut += "\" Size=\"";
    rOut += formatNumber(rRun.size, 4);
    rOut += "\"";
    if (rRun.charScale != 1.0)
    {
        rOut += " HScale=\"";
        rOut += formatNumber(rRun.charScale, 4);
        rOut += "\"";
    }
    if (rRun.readDirection != 0)
    {
        rOut += " ReadDirection=\"";
        rOut += std::to_string(rRun.readDirection);
        rOut += "\"";
    }
    if (rRun.charDirection != 0)
    {
        rOut += " CharDirection=\"";
        rOut += std::to_string(rRun.charDirection);
        rOut += "\"";
    }
    if (rRun.bold)
        rOut += " Weight=\"700\"";
    if (rRun.italic)
        rOut += " Italic=\"true\"";
    rOut += " Fill=\"";
    rOut += rObject.fill.visible ? "true" : "false";
    rOut += "\" Stroke=\"";
    rOut += rObject.stroke.visible ? "true" : "false";
    rOut += "\"";
    if (rObject.stroke.visible)
    {
        rOut += " LineWidth=\"";
        rOut += formatNumber(rObject.lineWidth, 4);
        rOut += "\"";
    }
    if (rObject.alpha < 1.0)
    {
        rOut += " Alpha=\"";
        rOut += formatNumber(std::round(rObject.alpha * 255.0), 0);
        rOut += "\"";
    }
    rOut += ">";
    appendColor(rOut, "FillColor", rObject.fill, m_impl->colorSpaceId);
    appendColor(rOut, "StrokeColor", rObject.stroke, m_impl->colorSpaceId);
    for (const auto& code : rRun.codes)
    {
        rOut += "<ofd:TextCode X=\"";
        rOut += formatNumber(code.x, 4);
        rOut += "\" Y=\"";
        rOut += formatNumber(code.y, 4);
        rOut += "\"";
        if (!code.advances.empty())
        {
            rOut += " DeltaX=\"";
            for (size_t i = 0; i < code.advances.size(); ++i)
            {
                if (i)
                    rOut += " ";
                rOut += formatNumber(code.advances[i], 4);
            }
            rOut += "\"";
        }
        if (!code.verticalAdvances.empty())
        {
            rOut += " DeltaY=\"";
            for (size_t i = 0; i < code.verticalAdvances.size(); ++i)
            {
                if (i)
                    rOut += " ";
                rOut += formatNumber(code.verticalAdvances[i], 4);
            }
            rOut += "\"";
        }
        rOut += ">";
        rOut += escapeXml(code.text).getStr();
        rOut += "</ofd:TextCode>";
    }
    appendClips(rOut, rObject.clips, rObject.placement);
    rOut += "</ofd:TextObject>";
}

void Package::addPath(const PathObject& rObject)
{
    std::string& rOut = m_impl->objects();
    rOut += "<ofd:PathObject ID=\"";
    appendId(rOut, nextId(m_impl->maxUnitID));
    appendBoundary(rOut, rObject.placement);
    rOut += " Fill=\"";
    rOut += rObject.fill ? "true" : "false";
    rOut += "\" Stroke=\"";
    rOut += rObject.stroke ? "true" : "false";
    rOut += "\"";
    if (rObject.fill && rObject.evenOdd)
        rOut += " Rule=\"Even-Odd\"";
    if (rObject.stroke)
    {
        rOut += " LineWidth=\"";
        rOut += formatNumber(rObject.lineWidth, 4);
        rOut += "\" Cap=\"";
        rOut += capName(rObject.cap);
        rOut += "\" Join=\"";
        rOut += joinName(rObject.join);
        rOut += "\"";
        if (!rObject.dashes.empty())
        {
            rOut += " DashPattern=\"";
            for (size_t i = 0; i < rObject.dashes.size(); ++i)
            {
                if (i)
                    rOut += " ";
                rOut += formatNumber(rObject.dashes[i], 4);
            }
            rOut += "\"";
            if (rObject.dashOffset != 0.0)
            {
                rOut += " DashOffset=\"";
                rOut += formatNumber(rObject.dashOffset, 4);
                rOut += "\"";
            }
        }
    }
    if (rObject.alpha < 1.0)
    {
        rOut += " Alpha=\"";
        rOut += formatNumber(std::round(rObject.alpha * 255.0), 0);
        rOut += "\"";
    }
    rOut += ">";
    if (rObject.fill && rObject.fillGradient)
    {
        rOut += "<ofd:FillColor><ofd:";
        appendGradient(rOut, *rObject.fillGradient, m_impl->colorSpaceId);
        rOut += "</ofd:FillColor>";
    }
    else
    {
        appendColor(rOut, "FillColor", rObject.fillColor, m_impl->colorSpaceId);
    }
    appendColor(rOut, "StrokeColor", rObject.strokeColor, m_impl->colorSpaceId);
    appendClips(rOut, rObject.clips, rObject.placement);
    rOut += "<ofd:AbbreviatedData>";
    appendCommands(rOut, rObject.commands);
    rOut += "</ofd:AbbreviatedData>";
    rOut += "</ofd:PathObject>";
}

void Package::addImage(const ImageObject& rObject)
{
    std::string& rOut = m_impl->objects();
    const sal_Int32 resourceId = m_impl->imageId(rObject);
    rOut += "<ofd:ImageObject ID=\"";
    appendId(rOut, nextId(m_impl->maxUnitID));
    appendBoundary(rOut, rObject.placement);
    rOut += " ResourceID=\"";
    appendId(rOut, resourceId);
    rOut += "\"";
    if (rObject.alpha < 1.0)
    {
        rOut += " Alpha=\"";
        rOut += formatNumber(std::round(rObject.alpha * 255.0), 0);
        rOut += "\"";
    }
    rOut += ">";
    appendClips(rOut, rObject.clips, rObject.placement);
    rOut += "</ofd:ImageObject>";
}

namespace
{
/// Product name that is written when a caller sets no creator at all; it is not
/// the author of the document.
constexpr std::u16string_view constCreator = u"LoongOffice";

/// Writes one DocInfo element, but only when it carries a value.
void appendDocInfoText(std::string& rOut, std::string_view rName, const OUString& rValue)
{
    if (rValue.isEmpty())
        return;
    rOut += "<ofd:";
    rOut += rName;
    rOut += ">";
    rOut += escapeXml(rValue).getStr();
    rOut += "</ofd:";
    rOut += rName;
    rOut += ">";
}

/// Everything of the DocInfo except the DocID.
std::string buildDocInfo(const Package::Impl& rImpl)
{
    std::string out;
    appendDocInfoText(out, "Title", rImpl.title);
    appendDocInfoText(out, "Author", rImpl.author);
    appendDocInfoText(out, "Subject", rImpl.subject);
    appendDocInfoText(out, "Keywords", rImpl.keywords);
    appendDocInfoText(out, "Creator",
                      rImpl.creator.isEmpty() ? OUString(constCreator) : rImpl.creator);
    out += "<ofd:CreatorVersion>26.2</ofd:CreatorVersion>";
    return out;
}

/** The 32 character DocID of the document.

    The OFD specification asks for a 32 character document identifier.  Instead
    of a random value the writer derives it from the content: the identifier is
    the hex form of the MD5 digest of the DocInfo, of the document part, of the
    resources and of every page (and of the images).  The DocID itself and the
    ZIP container are not part of the digest, so nothing is self referential and
    the timestamp of the container does not change the identity.

    Consequences, which the tests pin down:

    - exporting the same document twice produces the same DocID, so a re-export
      stays comparable part by part (a random UUID would make every export a
      different document);
    - any change of the content or of Title/Author/Subject/Keywords produces a
      different DocID, so two versions of a document are told apart;
    - no clock and no random source is involved, which also keeps the export
      reproducible.

    MD5 is not used as a security primitive here; it only has to spread the
    content over 128 bits, which is exactly the width of a DocID. */
std::string buildDocId(std::string_view rDocInfo, const std::vector<std::string>& rParts,
                       const Package::Impl& rImpl)
{
    rtlDigest pDigest = rtl_digest_createMD5();
    // A length prefix keeps two adjacent parts from exchanging bytes without
    // changing the digest.
    auto update = [pDigest](std::string_view rValue) {
        const std::string aLength = std::to_string(rValue.size()) + ":";
        rtl_digest_updateMD5(pDigest, aLength.data(), aLength.size());
        rtl_digest_updateMD5(pDigest, rValue.data(), rValue.size());
    };
    update(rDocInfo);
    for (const std::string& rPart : rParts)
        update(rPart);
    // The image bytes are not an XML part, their hash identifies the resource.
    for (const auto& [key, image] : rImpl.images)
    {
        (void)key;
        update(image.name);
        update(std::to_string(hashBytes(image.data)));
    }

    static const char* const s_digits = "0123456789abcdef";
    sal_uInt8 aDigest[RTL_DIGEST_LENGTH_MD5] = {};
    const sal_uInt32 nLength = sizeof(aDigest);
    std::string aDocId;
    if (rtl_digest_getMD5(pDigest, aDigest, nLength) == rtl_Digest_E_None)
    {
        aDocId.reserve(nLength * 2);
        for (sal_uInt32 i = 0; i < nLength; ++i)
        {
            aDocId += s_digits[aDigest[i] >> 4];
            aDocId += s_digits[aDigest[i] & 0x0f];
        }
    }
    rtl_digest_destroyMD5(pDigest);

    // rtl_digest_getMD5() only fails on a programming error; an all zero value
    // would read as "this document has no identifier".  Neither may produce an
    // invalid DocID, and a constant is better than nothing.
    if (aDocId.size() != 32 || aDocId.find_first_not_of('0') == std::string::npos)
        aDocId = "00000000000000000000000000000001";
    return aDocId;
}

std::string buildOfdXml(const Package::Impl& rImpl, std::string_view rDocId)
{
    std::string out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    out += "<ofd:OFD xmlns:ofd=\"";
    out += constNamespace;
    out += "\" Version=\"1.0\" DocType=\"OFD\"><ofd:DocBody><ofd:DocInfo><ofd:DocID>";
    out += rDocId;
    out += "</ofd:DocID>";
    out += buildDocInfo(rImpl);
    out += "</ofd:DocInfo>";
    out += "<ofd:DocRoot>Doc_0/Document.xml</ofd:DocRoot></ofd:DocBody></ofd:OFD>";
    return out;
}

std::string buildDocumentXml(const Package::Impl& rImpl)
{
    std::string out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    out += "<ofd:Document xmlns:ofd=\"";
    out += constNamespace;
    out += "\"><ofd:CommonData><ofd:MaxUnitID>";
    appendId(out, rImpl.maxUnitID);
    out += "</ofd:MaxUnitID><ofd:PageArea><ofd:PhysicalBox>0 0 ";
    double width = 210.0;
    double height = 297.0;
    if (!rImpl.pages.empty())
    {
        width = rImpl.pages.front().width;
        height = rImpl.pages.front().height;
    }
    out += formatNumber(width, 4);
    out += " ";
    out += formatNumber(height, 4);
    out += "</ofd:PhysicalBox></ofd:PageArea>";
    out += "<ofd:PublicRes>PublicRes.xml</ofd:PublicRes>";
    out += "<ofd:DocumentRes>DocumentRes.xml</ofd:DocumentRes>";
    out += "</ofd:CommonData><ofd:Pages>";
    for (size_t i = 0; i < rImpl.pages.size(); ++i)
    {
        out += "<ofd:Page ID=\"";
        appendId(out, rImpl.pages[i].id);
        out += "\" BaseLoc=\"Pages/Page_";
        out += std::to_string(i);
        out += "/Content.xml\"/>";
    }
    out += "</ofd:Pages></ofd:Document>";
    return out;
}

std::string buildPageContent(const PageContent& rPage)
{
    std::string out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    out += "<ofd:Page xmlns:ofd=\"";
    out += constNamespace;
    out += "\"><ofd:Area><ofd:PhysicalBox>0 0 ";
    out += formatNumber(rPage.width, 4);
    out += " ";
    out += formatNumber(rPage.height, 4);
    out += "</ofd:PhysicalBox></ofd:Area><ofd:Content><ofd:Layer ID=\"";
    appendId(out, rPage.id);
    out += "\" Type=\"Body\">";
    out += rPage.objects;
    out += "</ofd:Layer></ofd:Content></ofd:Page>";
    return out;
}

std::string buildPublicRes(const Package::Impl& rImpl)
{
    std::string out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    out += "<ofd:Res xmlns:ofd=\"";
    out += constNamespace;
    out += "\"><ofd:ColorSpaces><ofd:ColorSpace ID=\"";
    appendId(out, rImpl.colorSpaceId);
    out += "\" Type=\"RGB\" BitsPerComponent=\"8\"/></ofd:ColorSpaces><ofd:Fonts>";
    for (const auto& [key, id] : rImpl.fonts)
    {
        out += "<ofd:Font ID=\"";
        appendId(out, id);
        out += "\" FontName=\"";
        out += escapeXml(key.family).getStr();
        out += "\" FamilyName=\"";
        out += escapeXml(key.family).getStr();
        out += "\"";
        if (key.bold)
            out += " Bold=\"true\"";
        if (key.italic)
            out += " Italic=\"true\"";
        out += "/>";
    }
    out += "</ofd:Fonts></ofd:Res>";
    return out;
}

std::string buildDocumentRes(const Package::Impl& rImpl)
{
    std::string out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    out += "<ofd:Res xmlns:ofd=\"";
    out += constNamespace;
    out += "\"><ofd:MultiMedias>";
    for (const auto& [key, image] : rImpl.images)
    {
        (void)key;
        out += "<ofd:MultiMedia ID=\"";
        appendId(out, image.id);
        out += "\" Type=\"Image\"><ofd:MediaFile>";
        out += image.name;
        out += "</ofd:MediaFile></ofd:MultiMedia>";
    }
    out += "</ofd:MultiMedias></ofd:Res>";
    return out;
}
}

bool Package::store(const OUString& rTargetURL, OUString& rError)
{
    if (m_impl->page)
        endPage();
    if (m_impl->pages.empty())
    {
        rError = u"No page was exported"_ustr;
        return false;
    }

    OUString targetPath;
    if (osl::FileBase::getSystemPathFromFileURL(rTargetURL, targetPath) != osl::FileBase::E_None)
    {
        rError = u"Only local files can be exported as OFD"_ustr;
        return false;
    }

    if (m_impl->failStoreForTest)
    {
        m_impl->failStoreForTest = false;
        rError = u"Export failure injected for testing"_ustr;
        return false;
    }

    static sal_Int32 s_partCounter = 0;
    OUString partPath = targetPath + ".ofdpart" + OUString::number(++s_partCounter);
    OUString partURL;
    if (osl::FileBase::getFileURLFromSystemPath(partPath, partURL) != osl::FileBase::E_None)
    {
        rError = u"Unable to create the temporary OFD file"_ustr;
        return false;
    }

    bool ok = false;
    {
        SvFileStream stream(partPath, StreamMode::WRITE | StreamMode::TRUNC);
        if (!stream.IsOpen())
        {
            rError = u"Unable to write the OFD package"_ustr;
            return false;
        }
        // Every part is built once: the DocID is derived from them, and the
        // package keeps exactly the parts the identifier was computed over.
        const std::string aDocInfo = buildDocInfo(*m_impl);
        const std::string aDocument = buildDocumentXml(*m_impl);
        const std::string aPublicRes = buildPublicRes(*m_impl);
        const std::string aDocumentRes = buildDocumentRes(*m_impl);
        std::vector<std::string> aPageContents;
        aPageContents.reserve(m_impl->pages.size());
        for (const PageContent& rPage : m_impl->pages)
            aPageContents.push_back(buildPageContent(rPage));

        std::vector<std::string> aHashedParts;
        aHashedParts.reserve(3 + aPageContents.size());
        aHashedParts.push_back(aDocument);
        aHashedParts.push_back(aPublicRes);
        aHashedParts.push_back(aDocumentRes);
        aHashedParts.insert(aHashedParts.end(), aPageContents.begin(), aPageContents.end());
        const std::string aDocId = buildDocId(aDocInfo, aHashedParts, *m_impl);

        ZipWriter zip(stream);
        zip.add("OFD.xml", toBytes(buildOfdXml(*m_impl, aDocId)), true);
        zip.add("Doc_0/Document.xml", toBytes(aDocument), true);
        zip.add("Doc_0/PublicRes.xml", toBytes(aPublicRes), true);
        zip.add("Doc_0/DocumentRes.xml", toBytes(aDocumentRes), true);
        for (size_t i = 0; i < aPageContents.size(); ++i)
        {
            zip.add("Doc_0/Pages/Page_" + std::to_string(i) + "/Content.xml",
                    toBytes(aPageContents[i]), true);
        }
        for (auto& [key, image] : m_impl->images)
        {
            (void)key;
            zip.add("Doc_0/" + image.name, std::move(image.data), image.deflate);
        }
        ok = zip.finish();
        stream.Close();
    }
    if (!ok)
    {
        osl::File::remove(partURL);
        rError = u"Unable to write the OFD package"_ustr;
        return false;
    }

    // Replace the target only after the complete package was written.  The osl
    // file API works on URLs, not on system paths.
    osl::File::RC moveResult = osl::File::replace(partURL, rTargetURL);
    if (moveResult != osl::File::E_None)
    {
        osl::File::remove(partURL);
        rError = u"Unable to replace the target file"_ustr;
        return false;
    }
    SAL_INFO("filter.ofd", "Wrote " << m_impl->pages.size() << " page(s) to " << targetPath);
    return true;
}

OString escapeXml(std::u16string_view rText)
{
    OUStringBuffer buffer(static_cast<sal_Int32>(rText.size()) + 16);
    for (const sal_Unicode c : rText)
    {
        switch (c)
        {
            case u'&':
                buffer.append("&amp;");
                break;
            case u'<':
                buffer.append("&lt;");
                break;
            case u'>':
                buffer.append("&gt;");
                break;
            case u'"':
                buffer.append("&quot;");
                break;
            case u'\'':
                buffer.append("&apos;");
                break;
            default:
                if (c < 0x20 && c != u'\t' && c != u'\n' && c != u'\r')
                {
                    // OFD escapes control characters as \XXXX.
                    char escaped[8];
                    std::snprintf(escaped, sizeof(escaped), "\\%04X", unsigned(c));
                    buffer.appendAscii(escaped);
                }
                else
                    buffer.append(c);
                break;
        }
    }
    return OUStringToOString(buffer.makeStringAndClear(), RTL_TEXTENCODING_UTF8);
}

OString formatNumber(double value, sal_Int32 nDecimals)
{
    if (!rtl::math::isFinite(value))
        value = 0.0;
    return OUStringToOString(
        rtl::math::doubleToUString(value, rtl_math_StringFormat_F, nDecimals, '.', true),
        RTL_TEXTENCODING_ASCII_US);
}
}
