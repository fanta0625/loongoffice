/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#pragma once

#include <rtl/ustring.hxx>
#include <sal/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace filter::ofd
{
/** Geometry of the OFD package writer.

    All coordinates are millimetres in the OFD page coordinate system: the
    origin is the top left corner of the page and Y grows downwards.  An object
    is placed by its Boundary (an axis aligned box in page space) and its CTM
    (the 2x3 matrix mapping the object's local coordinates to the page):

        page = Boundary.topLeft + CTM * local

    Readers clip an object to its Boundary, and the writer therefore keeps local
    geometry inside [0,Boundary.width] x [0,Boundary.height]. */

/** Straight sRGB colour with a separate alpha factor. */
struct Rgb
{
    double r = 0.0;
    double g = 0.0;
    double b = 0.0;
};

struct Color
{
    bool visible = false;
    Rgb rgb;
    double alpha = 1.0;
};

enum class LineCap
{
    Butt,
    Round,
    Square
};

enum class LineJoin
{
    Miter,
    Round,
    Bevel
};

/** One abbreviated path command: 'M', 'L', 'Q', 'B', 'A' or 'C' (close), with
    the point values in local millimetres.  Unused points stay zero. */
struct PathCommand
{
    char op = 'M';
    std::array<double, 7> points{};
};

/** An OFD clip area.  Boundaries are applied in local object space. */
struct ClipPath
{
    std::vector<PathCommand> commands;
    bool evenOdd = false;
};

/** Family name that stands in for a run whose font carries no family name.
    The mapper resolves an unnamed font to a family that fits the text and the
    generic family of the recording; the package writer uses this name so that
    PublicRes.xml can never contain an empty FontName/FamilyName. */
inline constexpr const char16_t* const fallbackFontFamily = u"DejaVu Sans";

/** Object placement: Boundary in page millimetres plus the local to page CTM. */
struct Placement
{
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    double height = 0.0;
    std::array<double, 6> ctm{ 1.0, 0.0, 0.0, 1.0, 0.0, 0.0 };

    void set(const double left, const double top, const double right, const double bottom)
    {
        x = left;
        y = top;
        width = right - left;
        height = bottom - top;
    }
};

/** Gradient fill of a path, in local coordinates. */
struct Gradient
{
    enum class Kind
    {
        Axial,
        Radial
    };
    Kind kind = Kind::Axial;
    double startX = 0.0;
    double startY = 0.0;
    double endX = 0.0;
    double endY = 0.0;
    double startRadius = 0.0;
    double endRadius = 0.0;
    struct Stop
    {
        double offset;
        Rgb color;
        double alpha;
    };
    std::vector<Stop> stops;
    bool extendStart = false;
    bool extendEnd = false;
};

/** One <ofd:TextCode>.  x/y is the baseline origin of the first character,
    advances holds one width per character (UTF-16 index of the OFD text). */
struct TextCode
{
    OUString text;
    double x = 0.0;
    double y = 0.0;
    std::vector<double> advances;
};

/** Characters of one font.  One object carries one font, so that every run of
    a text drawn with mixed fonts becomes its own OFD text object. */
struct TextRun
{
    OUString familyName;
    bool bold = false;
    bool italic = false;
    /** Font size in local millimetres (before the object CTM is applied). */
    double size = 0.0;
    double charScale = 1.0;
    /** One or more text codes.  Positions are local millimetres. */
    std::vector<TextCode> codes;
};

/** Optional per-code advances of a text object, kept outside TextCode so that
    adding vertical text does not change the layout of the public TextCode
    structure. */
struct TextCodeExtension
{
    /** DeltaY: one advance per character of a vertical run.  Empty for
        horizontal text, which keeps the existing DeltaX only output. */
    std::vector<double> verticalAdvances;
};

/** Optional direction of a text run, kept outside TextRun so that adding
    vertical and RTL text does not change the layout of the public TextRun
    structure. */
struct TextRunExtension
{
    /** The direction the run advances in, in degrees (OFD ReadDirection): 0 is
        horizontal left to right, 90 is vertical top to bottom, 180 is right to
        left.  Values other than 0 are written as an attribute. */
    int readDirection = 0;
    /** Extra rotation of every glyph about its own origin, in degrees (OFD
        CharDirection).  A vertical run turns its Latin and digit glyphs with it
        and keeps the upright glyphs (CJK) in a separate object without it. */
    int charDirection = 0;
};

/** Optional metadata for a TextObject and its TextCode children.  Passed to the
    extended Package::addText() overload; the original addText() call keeps its
    behaviour and ABI. */
struct TextObjectExtension
{
    TextRunExtension run;
    /** Parallel to TextObject::run.codes; missing trailing entries mean no
        extension data for that code. */
    std::vector<TextCodeExtension> codes;
};

struct TextObject
{
    Placement placement;
    TextRun run;
    Color fill;
    Color stroke;
    double lineWidth = 0.0;
    double alpha = 1.0;
    std::vector<ClipPath> clips;
};

struct PathObject
{
    Placement placement;
    std::vector<PathCommand> commands;
    bool fill = false;
    bool stroke = true;
    bool evenOdd = false;
    Color fillColor;
    Color strokeColor;
    double lineWidth = 0.0;
    LineCap cap = LineCap::Butt;
    LineJoin join = LineJoin::Miter;
    std::vector<double> dashes;
    double dashOffset = 0.0;
    double alpha = 1.0;
    std::vector<ClipPath> clips;
    std::unique_ptr<Gradient> fillGradient;
};

struct ImageObject
{
    Placement placement;
    /** Encoded image bytes (PNG or JPEG). */
    std::vector<sal_uInt8> data;
    /** Lower case file extension without the dot. */
    OUString extension;
    double alpha = 1.0;
    std::vector<ClipPath> clips;
};

/** One node of the document outline: the bookmark tree of a document, which for
    a presentation is the list of slides.

    The entries of a package are a pre-order tree: an entry is the child of the
    closest preceding entry with a smaller depth.  A depth may therefore not
    skip a level; setOutlines() clamps it. */
struct OutlineEntry
{
    /** Title shown to the reader.  The OFD outline node requires a title, so an
        entry without one is dropped. */
    OUString title;
    /** Nesting depth, 0 for a top level entry. */
    int depth = 0;
    /** Exported page index the entry jumps to, or -1 for an entry without a
        destination (it then carries no action at all). */
    sal_Int32 page = -1;
};

/** Kind of target of a page link. */
enum class LinkKind
{
    /** An external address (OFD URI action). */
    Uri,
    /** Another page of the same package (OFD Goto action). */
    Page
};

/** One interactive area of a page, written as an OFD annotation of type Link.

    Readers only make an annotation clickable when it has an appearance with a
    boundary, so the area is required and zero sized links are dropped. */
struct LinkAnnot
{
    /** Area in page millimetres.  Only x/y/width/height are used, an annotation
        has no local coordinate system of its own. */
    Placement placement;
    LinkKind kind = LinkKind::Uri;
    /** Target of a Uri link. */
    OUString uri;
    /** Exported page index of a Page link. */
    sal_Int32 page = -1;
};

/** Writes an OFD package (OFD.xml, document part, page content and resources).

    The package is written to a temporary file in one step: the parts are
    streamed out while they are built, and the target is only replaced after the
    whole container was written, so an existing target file stays intact when
    writing fails or is cancelled.

    The DocInfo of OFD.xml carries the metadata of the document.  A property that
    is empty (or only whitespace) is not written at all, because an empty
    element would make readers show an empty value instead of none.  The DocID
    is a content derived version 3 UUID in the 32 character text form the
    standard asks for, see the comment of the implementation. */
class SAL_DLLPUBLIC Package
{
public:
    struct Warning
    {
        sal_Int32 page = -1;
        OUString kind;
        OUString detail;
    };

    Package();
    ~Package();
    Package(Package const&) = delete;
    Package& operator=(Package const&) = delete;

    void setTitle(const OUString& rTitle);
    void setCreator(const OUString& rCreator);
    void setAuthor(const OUString& rAuthor);
    void setSubject(const OUString& rSubject);
    /** Keywords of the document, one OFD Keyword element each.

        The standard keeps the keywords as a list of Keyword nodes, so a caller
        passes its keyword list as it is: a comma inside one keyword stays part
        of that keyword and does not separate two of them.  An empty keyword (or
        one that is only whitespace) is dropped, an empty list writes no element
        at all. */
    void setKeywords(std::vector<OUString> aKeywords);

    /** Starts a new page whose PhysicalBox is widthMM x heightMM. */
    void startPage(double widthMM, double heightMM);
    /** Adds the page content collected since startPage() to the package. */
    void endPage();

    void addText(const TextObject& rObject);
    /** Adds a text object with optional direction and vertical-advance
        metadata, without changing the layout of TextObject or its nested
        public structures. */
    void addText(const TextObject& rObject, const TextObjectExtension& rExtension);
    void addPath(const PathObject& rObject);
    void addImage(const ImageObject& rObject);

    /** Replaces the outline of the document.  Entries without a title are
        dropped and the depth is clamped to the preceding entries, so the
        written tree is always well formed.  An empty outline writes no
        <ofd:Outlines> element at all. */
    void setOutlines(std::vector<OutlineEntry> aOutlines);
    /** Adds one link area to an exported page (0 based).  A link whose page is
        not part of the package is dropped when the package is written. */
    void addLink(sal_Int32 nPage, const LinkAnnot& rLink);

    /** Number of outline entries of the document, for logs and tests. */
    size_t getOutlineCount() const;

    /** Notes a degraded object for the export report. */
    void addWarning(sal_Int32 nPage, std::u16string_view rKind, const OUString& rDetail);

    std::vector<Warning>& getWarnings();
    sal_Int32 getPageCount() const;

    /** Writes the whole package to rTargetURL and replaces the file only when
        every part could be written.  Returns false and sets rError otherwise. */
    bool store(const OUString& rTargetURL, OUString& rError);

    /** Testing hook: the next store() fails after the package was built. */
    void failNextStoreForTest();

    struct Impl;

private:
    std::unique_ptr<Impl> m_impl;
};

/** Escape a string for XML content. */
SAL_DLLPUBLIC OString escapeXml(std::u16string_view rText);
/** Format a number the way OFD readers expect it (locale independent). */
SAL_DLLPUBLIC OString formatNumber(double value, sal_Int32 nDecimals = 4);
}
