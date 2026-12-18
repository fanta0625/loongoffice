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

/// One entry of the central directory; the caller's bytes are not kept.
struct ZipEntryData
{
    std::string name;
    sal_uInt32 crc = 0;
    sal_uInt32 compressedSize = 0;
    sal_uInt32 storedSize = 0;
    sal_uInt16 method = 0;
    sal_uInt32 offset = 0;
};

/** Minimal ZIP writer; OFD only needs stored and deflated entries.

    Every entry is written to the stream as soon as it is added.

    The bytes of a part are only borrowed for the call: they are hashed,
    optionally compressed and written before add() returns, and only the central
    directory data is kept.  The package therefore never holds a second copy of
    a page (the caller keeps the one it built), and a part streamed out this way
    cannot refer to a buffer that went away.  The output is the same local file
    header / data / central directory sequence as before. */
class ZipWriter
{
public:
    explicit ZipWriter(SvStream& rStream)
        : m_stream(rStream)
    {
    }

    void add(std::string_view rName, std::string_view rData, bool bDeflate)
    {
        std::vector<sal_uInt8> aCompressed;
        bool bCompressed = false;
        if (bDeflate)
        {
            aCompressed = deflateBytes(reinterpret_cast<const sal_uInt8*>(rData.data()),
                                       rData.size());
            bCompressed = !aCompressed.empty() && aCompressed.size() < rData.size();
            if (!bCompressed)
                aCompressed.clear();
        }

        ZipEntryData entry;
        entry.name = std::string(rName);
        entry.crc = crc32Of(reinterpret_cast<const sal_uInt8*>(rData.data()), rData.size());
        entry.method = bCompressed ? 8 : 0;
        entry.storedSize = static_cast<sal_uInt32>(rData.size());
        entry.compressedSize
            = static_cast<sal_uInt32>(bCompressed ? aCompressed.size() : rData.size());
        entry.offset = m_stream.Tell();

        writeLe32(m_stream, 0x04034b50);
        writeLe16(m_stream, 20);
        writeLe16(m_stream, 0);
        writeLe16(m_stream, entry.method);
        writeLe16(m_stream, 0);
        writeLe16(m_stream, 0x21); // 1980-01-01
        writeLe32(m_stream, entry.crc);
        writeLe32(m_stream, entry.compressedSize);
        writeLe32(m_stream, entry.storedSize);
        writeLe16(m_stream, entry.name.size());
        writeLe16(m_stream, 0);
        if (!entry.name.empty())
            m_stream.WriteBytes(entry.name.data(), entry.name.size());
        if (bCompressed)
            m_stream.WriteBytes(aCompressed.data(), aCompressed.size());
        else if (!rData.empty())
            m_stream.WriteBytes(rData.data(), rData.size());

        m_entries.push_back(std::move(entry));
    }

    bool finish()
    {
        const sal_uInt32 directoryOffset = m_stream.Tell();
        for (const auto& entry : m_entries)
        {
            writeLe32(m_stream, 0x02014b50);
            writeLe16(m_stream, 20);
            writeLe16(m_stream, 20);
            writeLe16(m_stream, 0);
            writeLe16(m_stream, entry.method);
            writeLe16(m_stream, 0);
            writeLe16(m_stream, 0x21);
            writeLe32(m_stream, entry.crc);
            writeLe32(m_stream, entry.compressedSize);
            writeLe32(m_stream, entry.storedSize);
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
    /// Document outline, a pre-order tree.
    std::vector<OutlineEntry> outlines;
    /// Link areas per exported page index; the identifier is the OFD unit ID of
    /// the annotation and is assigned when the link is added.
    std::map<sal_Int32, std::vector<std::pair<sal_Int32, LinkAnnot>>> links;
    /// DocInfo of OFD.xml; an empty value is not written.
    OUString title;
    OUString creator;
    OUString author;
    OUString subject;
    /// Another element per keyword, the way the standard keeps the list.
    std::vector<OUString> keywords;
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
void Package::setKeywords(std::vector<OUString> aKeywords)
{
    // A keyword is its own element, so one that is empty (or only whitespace)
    // would become an empty node and is dropped instead.
    m_impl->keywords.clear();
    m_impl->keywords.reserve(aKeywords.size());
    for (OUString& rKeyword : aKeywords)
    {
        rKeyword = rKeyword.trim();
        if (!rKeyword.isEmpty())
            m_impl->keywords.push_back(std::move(rKeyword));
    }
}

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

void Package::setOutlines(std::vector<OutlineEntry> aOutlines)
{
    // An outline node requires a title and a well formed tree, so entries are
    // normalised here instead of trusting the caller: no title means no node,
    // and the depth never skips a level.
    m_impl->outlines.clear();
    m_impl->outlines.reserve(aOutlines.size());
    for (auto& rEntry : aOutlines)
    {
        rEntry.title = rEntry.title.trim();
        if (rEntry.title.isEmpty())
            continue;
        const size_t nLimit = m_impl->outlines.empty() ? 0 : size_t(m_impl->outlines.back().depth) + 1;
        rEntry.depth = static_cast<int>(std::min(std::max(0, rEntry.depth), int(nLimit)));
        m_impl->outlines.push_back(std::move(rEntry));
    }
}

void Package::addLink(sal_Int32 nPage, const LinkAnnot& rLink)
{
    // A link that cannot be followed is not written: an empty target and an
    // area without an extent are both unusable for a reader.
    if (nPage < 0 || rLink.placement.width <= 0.0 || rLink.placement.height <= 0.0)
        return;
    LinkAnnot aLink = rLink;
    if (aLink.kind == LinkKind::Uri)
    {
        aLink.uri = aLink.uri.trim();
        if (aLink.uri.isEmpty())
            return;
    }
    else if (aLink.page < 0)
        return;
    m_impl->links[nPage].emplace_back(nextId(m_impl->maxUnitID), std::move(aLink));
}

size_t Package::getOutlineCount() const { return m_impl->outlines.size(); }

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
    // The stops are placed directly on the axis (no repetition along it), so
    // MapType stays Direct; Extend selects whether the end colours continue
    // beyond the first and the last stop (1 start, 2 end, 3 both).
    rTarget += " MapType=\"Direct\"";
    if (rGradient.extendStart && rGradient.extendEnd)
        rTarget += " Extend=\"3\"";
    else if (rGradient.extendStart)
        rTarget += " Extend=\"1\"";
    else if (rGradient.extendEnd)
        rTarget += " Extend=\"2\"";
    else
        rTarget += " Extend=\"0\"";
    rTarget += ">";
    for (const auto& stop : rGradient.stops)
    {
        rTarget += "<ofd:Segment Position=\"";
        rTarget += formatNumber(std::clamp(stop.offset, 0.0, 1.0), 6);
        rTarget += "\"><ofd:Color ColorSpace=\"";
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
        rTarget += "/></ofd:Segment>";
    }
    rTarget += rGradient.kind == Gradient::Kind::Radial ? "</ofd:RadialShd>" : "</ofd:AxialShd>";
}
}

void Package::addText(const TextObject& rObject)
{
    addText(rObject, TextObjectExtension{});
}

void Package::addText(const TextObject& rObject, const TextObjectExtension& rExtension)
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
    if (rExtension.run.readDirection != 0)
    {
        rOut += " ReadDirection=\"";
        rOut += std::to_string(rExtension.run.readDirection);
        rOut += "\"";
    }
    if (rExtension.run.charDirection != 0)
    {
        rOut += " CharDirection=\"";
        rOut += std::to_string(rExtension.run.charDirection);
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
    for (size_t nCode = 0; nCode < rRun.codes.size(); ++nCode)
    {
        const TextCode& code = rRun.codes[nCode];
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
        if (nCode < rExtension.codes.size()
            && !rExtension.codes[nCode].verticalAdvances.empty())
        {
            const std::vector<double>& rVerticalAdvances
                = rExtension.codes[nCode].verticalAdvances;
            rOut += " DeltaY=\"";
            for (size_t i = 0; i < rVerticalAdvances.size(); ++i)
            {
                if (i)
                    rOut += " ";
                rOut += formatNumber(rVerticalAdvances[i], 4);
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
        rOut += "<ofd:FillColor>";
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

/// The keyword list: the standard keeps one Keyword element per keyword, so a
/// comma inside a keyword is part of that keyword and not a separator.
void appendDocInfoKeywords(std::string& rOut, const std::vector<OUString>& rKeywords)
{
    if (rKeywords.empty())
        return;
    rOut += "<ofd:Keywords>";
    for (const OUString& rKeyword : rKeywords)
    {
        rOut += "<ofd:Keyword>";
        rOut += escapeXml(rKeyword).getStr();
        rOut += "</ofd:Keyword>";
    }
    rOut += "</ofd:Keywords>";
}

/// Everything of the DocInfo except the DocID.
std::string buildDocInfo(const Package::Impl& rImpl)
{
    std::string out;
    appendDocInfoText(out, "Title", rImpl.title);
    appendDocInfoText(out, "Author", rImpl.author);
    appendDocInfoText(out, "Subject", rImpl.subject);
    appendDocInfoKeywords(out, rImpl.keywords);
    appendDocInfoText(out, "Creator",
                      rImpl.creator.isEmpty() ? OUString(constCreator) : rImpl.creator);
    out += "<ofd:CreatorVersion>26.2</ofd:CreatorVersion>";
    return out;
}

/** The 32 character DocID of the document.

    The standard defines the DocID as the identifier of the file, generated with
    the UUID algorithm and written as 32 characters: the hexadecimal form of the
    UUID without its dashes.  Instead of a random identifier the writer derives
    it from the content, as a name based UUID (version 3 of RFC 4122): the MD5
    digest of a fixed namespace UUID and of the DocInfo, the document part, the
    resources and every page (and of the images).  The version and the variant
    bits of the result are set to the values a version 3 UUID requires, so the
    value is a valid UUID and not an arbitrary 128 bit number.  The DocID itself
    and the ZIP container are not part of the digest, so nothing is self
    referential and the timestamp of the container does not change the identity.

    Consequences, which the tests pin down:

    - exporting the same document twice produces the same DocID, so a re-export
      stays comparable part by part (a random UUID would make every export a
      different document);
    - any change of the content or of Title/Author/Subject/Keywords produces a
      different DocID, so two versions of a document are told apart;
    - no clock and no random source is involved, which also keeps the export
      reproducible.

    MD5 is not used as a security primitive here; it only has to spread the
    content over the 128 bits of the identifier. */
std::string buildDocId(std::string_view rDocInfo, const std::vector<std::string_view>& rParts,
                       const Package::Impl& rImpl)
{
    // Version 3 of a UUID hashes the 16 bytes of a namespace UUID before the
    // name.  The parts are hashed as views of the buffers that are written
    // afterwards, so the page XML exists once in memory, not twice.
    static constexpr sal_uInt8 s_namespace[16] = { 0x6b, 0xa7, 0xb8, 0x11, 0x9d, 0xad,
                                                   0x11, 0xd1, 0x80, 0xb4, 0x00, 0xc0,
                                                   0x4f, 0xd4, 0x30, 0xc8 };
    rtlDigest pDigest = rtl_digest_createMD5();
    rtl_digest_updateMD5(pDigest, s_namespace, sizeof(s_namespace));
    // A length prefix keeps two adjacent parts from exchanging bytes without
    // changing the digest.
    auto update = [pDigest](std::string_view rValue) {
        const std::string aLength = std::to_string(rValue.size()) + ":";
        rtl_digest_updateMD5(pDigest, aLength.data(), aLength.size());
        rtl_digest_updateMD5(pDigest, rValue.data(), rValue.size());
    };
    update(rDocInfo);
    for (const std::string_view rPart : rParts)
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
    sal_uInt32 nLength = sizeof(aDigest);
    std::string aDocId;
    if (rtl_digest_getMD5(pDigest, aDigest, nLength) == rtl_Digest_E_None
        && nLength == sizeof(aDigest))
    {
        // A version 3 UUID carries the version in the high nibble of octet 6 and
        // the RFC 4122 variant (10xx) in the high bits of octet 8.  The MD5
        // bytes alone would leave both to chance, which is what an identifier
        // read as a UUID must not do.
        aDigest[6] = static_cast<sal_uInt8>((aDigest[6] & 0x0f) | 0x30);
        aDigest[8] = static_cast<sal_uInt8>((aDigest[8] & 0x3f) | 0x80);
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
    // invalid DocID, so the fallback is a constant, valid version 3 UUID.
    if (aDocId.size() != 32 || aDocId.find_first_not_of('0') == std::string::npos)
        aDocId = "00000000000030008000000000000001";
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

/** Names of the annotation parts, relative to the document part.

    OFD keeps annotations outside the page content: Document.xml points at an
    index that lists the annotation file of every page.  The names are fixed so
    that two exports of the same document stay comparable. */
constexpr std::string_view constAnnotationIndex = "Annotations/Annotations.xml";
constexpr std::string_view constAnnotationDir = "Annotations/";

bool hasLinks(const Package::Impl& rImpl) { return !rImpl.links.empty(); }

/** Drops the links the package cannot carry.

    A link is attached to an exported page and a page link to another exported
    page, so the page count decides whether a link is usable. */
void pruneLinks(Package::Impl& rImpl)
{
    const sal_Int32 nPageCount = static_cast<sal_Int32>(rImpl.pages.size());
    auto knownPage = [nPageCount](sal_Int32 nPage) { return nPage >= 0 && nPage < nPageCount; };
    for (auto it = rImpl.links.begin(); it != rImpl.links.end();)
    {
        auto& rItems = it->second;
        rItems.erase(std::remove_if(rItems.begin(), rItems.end(),
                                    [&knownPage](const auto& rItem) {
                                        return rItem.second.kind == LinkKind::Page
                                               && !knownPage(rItem.second.page);
                                    }),
                     rItems.end());
        if (!knownPage(it->first) || rItems.empty())
            it = rImpl.links.erase(it);
        else
            ++it;
    }
}

/** The outline of the document.

    A node carries its title, the action that jumps to its page and its child
    nodes.  The standard nests the children of a node directly inside it, so the
    tree is written with a stack of open nodes: the closed nodes of the previous
    entry are closed first.  An entry without a destination carries no Actions
    element at all, which a reader shows as a plain (non clickable) title. */
std::string buildOutlines(const Package::Impl& rImpl)
{
    std::string out = "<ofd:Outlines>";
    int openDepth = -1;
    for (const auto& rEntry : rImpl.outlines)
    {
        while (openDepth >= rEntry.depth)
        {
            out += "</ofd:OutlineElem>";
            --openDepth;
        }
        out += "<ofd:OutlineElem Title=\"";
        out += escapeXml(rEntry.title).getStr();
        out += "\"";
        if (rEntry.page >= 0 && rEntry.page < sal_Int32(rImpl.pages.size()))
        {
            out += "><ofd:Actions><ofd:Action Event=\"CLICK\"><ofd:Goto><ofd:Dest PageID=\"";
            appendId(out, rImpl.pages[rEntry.page].id);
            out += "\"/></ofd:Goto></ofd:Action></ofd:Actions>";
        }
        else
        {
            out += ">";
        }
        ++openDepth;
    }
    while (openDepth >= 0)
    {
        out += "</ofd:OutlineElem>";
        --openDepth;
    }
    out += "</ofd:Outlines>";
    return out;
}

/** The index of the pages that carry annotations.

    The location of an annotation file is relative to this index, and a page is
    referenced by the ID its <ofd:Page> element carries in Document.xml. */
std::string buildAnnotationIndex(const Package::Impl& rImpl)
{
    std::string out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    out += "<ofd:Annotations xmlns:ofd=\"";
    out += constNamespace;
    out += "\">";
    for (const auto& [nPage, rLinks] : rImpl.links)
    {
        if (rLinks.empty() || nPage < 0 || nPage >= sal_Int32(rImpl.pages.size()))
            continue;
        out += "<ofd:Page PageID=\"";
        appendId(out, rImpl.pages[nPage].id);
        out += "\"><ofd:FileLoc>Page_";
        out += std::to_string(nPage);
        out += ".xml</ofd:FileLoc></ofd:Page>";
    }
    out += "</ofd:Annotations>";
    return out;
}

/// The annotation file of one page: one <ofd:Annot> per link area.
std::string buildPageAnnotations(const Package::Impl& rImpl, sal_Int32 nPage)
{
    std::string out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    out += "<ofd:PageAnnot xmlns:ofd=\"";
    out += constNamespace;
    out += "\">";
    const auto it = rImpl.links.find(nPage);
    if (it != rImpl.links.end())
    {
        for (const auto& [nId, rLink] : it->second)
        {
            out += "<ofd:Annot ID=\"";
            appendId(out, nId);
            // A link annotation draws nothing of its own: its appearance only
            // carries the area a reader makes clickable.
            out += "\" Type=\"Link\" Visible=\"true\"><ofd:Appearance Boundary=\"";
            out += formatNumber(rLink.placement.x, 4);
            out += " ";
            out += formatNumber(rLink.placement.y, 4);
            out += " ";
            out += formatNumber(rLink.placement.width, 4);
            out += " ";
            out += formatNumber(rLink.placement.height, 4);
            out += "\"/><ofd:Actions><ofd:Action Event=\"CLICK\">";
            if (rLink.kind == LinkKind::Uri)
            {
                out += "<ofd:URI URI=\"";
                out += escapeXml(rLink.uri).getStr();
                out += "\"/>";
            }
            else
            {
                out += "<ofd:Goto><ofd:Dest PageID=\"";
                appendId(out, rImpl.pages[rLink.page].id);
                out += "\"/></ofd:Goto>";
            }
            out += "</ofd:Action></ofd:Actions></ofd:Annot>";
        }
    }
    out += "</ofd:PageAnnot>";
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
    out += "</ofd:Pages>";
    if (!rImpl.outlines.empty())
        out += buildOutlines(rImpl);
    if (hasLinks(rImpl))
    {
        out += "<ofd:Annotations>";
        out += constAnnotationIndex;
        out += "</ofd:Annotations>";
    }
    out += "</ofd:Document>";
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
        // package writes exactly the parts the identifier was computed over.
        pruneLinks(*m_impl);
        const std::string aDocInfo = buildDocInfo(*m_impl);
        const std::string aDocument = buildDocumentXml(*m_impl);
        const std::string aPublicRes = buildPublicRes(*m_impl);
        const std::string aDocumentRes = buildDocumentRes(*m_impl);
        std::vector<std::string> aPageContents;
        aPageContents.reserve(m_impl->pages.size());
        for (const PageContent& rPage : m_impl->pages)
            aPageContents.push_back(buildPageContent(rPage));
        // Annotations live in their own parts: an index that lists the pages
        // with annotations and one file per such page.
        std::string aAnnotationIndex;
        std::vector<std::pair<sal_Int32, std::string>> aPageAnnotations;
        if (hasLinks(*m_impl))
        {
            aAnnotationIndex = buildAnnotationIndex(*m_impl);
            for (const auto& [nPage, rLinks] : m_impl->links)
                aPageAnnotations.emplace_back(nPage, buildPageAnnotations(*m_impl, nPage));
        }

        // The digest only refers to the parts: the page XML is hashed and
        // written from the same buffer instead of being copied once more.
        std::vector<std::string_view> aHashedParts;
        aHashedParts.reserve(4 + aPageContents.size() + aPageAnnotations.size());
        aHashedParts.push_back(aDocument);
        aHashedParts.push_back(aPublicRes);
        aHashedParts.push_back(aDocumentRes);
        aHashedParts.insert(aHashedParts.end(), aPageContents.begin(), aPageContents.end());
        if (!aAnnotationIndex.empty())
        {
            aHashedParts.push_back(aAnnotationIndex);
            for (const auto& [nPage, rPart] : aPageAnnotations)
            {
                (void)nPage;
                aHashedParts.push_back(rPart);
            }
        }
        const std::string aDocId = buildDocId(aDocInfo, aHashedParts, *m_impl);
        const std::string aOfdXml = buildOfdXml(*m_impl, aDocId);

        // Every part is written while its buffer is alive: the writer streams
        // the bytes out as they are added, so the package never holds a second
        // copy of a page, and the resource bytes stay in the package (a moved
        // out image would be gone when the same package is stored again).
        ZipWriter zip(stream);
        zip.add("OFD.xml", aOfdXml, true);
        zip.add("Doc_0/Document.xml", aDocument, true);
        zip.add("Doc_0/PublicRes.xml", aPublicRes, true);
        zip.add("Doc_0/DocumentRes.xml", aDocumentRes, true);
        if (!aAnnotationIndex.empty())
        {
            zip.add("Doc_0/" + std::string(constAnnotationIndex), aAnnotationIndex, true);
            for (const auto& [nPage, rPart] : aPageAnnotations)
            {
                zip.add("Doc_0/" + std::string(constAnnotationDir) + "Page_"
                            + std::to_string(nPage) + ".xml",
                        rPart, true);
            }
        }
        for (size_t i = 0; i < aPageContents.size(); ++i)
        {
            zip.add("Doc_0/Pages/Page_" + std::to_string(i) + "/Content.xml", aPageContents[i],
                    true);
        }
        for (const auto& [key, image] : m_impl->images)
        {
            (void)key;
            const std::string_view aBytes
                = image.data.empty()
                      ? std::string_view()
                      : std::string_view(reinterpret_cast<const char*>(image.data.data()),
                                         image.data.size());
            zip.add("Doc_0/" + image.name, aBytes, image.deflate);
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
