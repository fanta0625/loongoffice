/* This file is part of the LibreOffice project.
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "metafilemapper.hxx"

#include <filter/ofd/OfdPackage.hxx>

#include <basegfx/matrix/b2dhommatrix.hxx>
#include <basegfx/matrix/b2dhommatrixtools.hxx>
#include <basegfx/polygon/b2dpolygon.hxx>
#include <basegfx/polygon/b2dpolygontools.hxx>
#include <basegfx/polygon/b2dpolypolygon.hxx>
#include <basegfx/polygon/b2dpolypolygontools.hxx>
#include <basegfx/range/b2drange.hxx>
#include <com/sun/star/drawing/LineCap.hpp>
#include <com/sun/star/i18n/CharacterIteratorMode.hpp>
#include <com/sun/star/i18n/XBreakIterator.hpp>
#include <com/sun/star/lang/Locale.hpp>
#include <o3tl/unit_conversion.hxx>
#include <rtl/math.hxx>
#include <sal/log.hxx>
#include <tools/fract.hxx>
#include <tools/mapunit.hxx>
#include <tools/poly.hxx>
#include <tools/stream.hxx>
#include <unicode/uchar.h>
#include <vcl/bitmap.hxx>
#include <vcl/alpha.hxx>
#include <vcl/gdimtf.hxx>
#include <vcl/gradient.hxx>
#include <vcl/metaact.hxx>
#include <vcl/outdev.hxx>
#include <vcl/filter/PngImageWriter.hxx>
#include <vcl/region.hxx>
#include <vcl/rendercontext/State.hxx>
#include <vcl/svapp.hxx>
#include <vcl/virdev.hxx>
#include <vcl/graph.hxx>
#include <vcl/metric.hxx>
#include <vcl/unohelp.hxx>
#include <vcl/wall.hxx>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace filter::ofd
{
namespace
{
constexpr double constMMPerLogical = 0.01;
constexpr double constRasterDPI = 300.0;

Point roundedPoint(const basegfx::B2DPoint& rPoint)
{
    return Point(basegfx::fround<tools::Long>(rPoint.getX()),
                 basegfx::fround<tools::Long>(rPoint.getY()));
}

basegfx::B2DPoint toMM(const Point& rPoint, const MapMode& rMapMode)
{
    const Point aPoint = OutputDevice::LogicToLogic(rPoint, rMapMode, MapMode(MapUnit::Map100thMM));
    return basegfx::B2DPoint(aPoint.X() * constMMPerLogical, aPoint.Y() * constMMPerLogical);
}

double toMM(tools::Long nValue, const MapMode& rMapMode, bool bVertical)
{
    const Size aSize = OutputDevice::LogicToLogic(
        bVertical ? Size(0, nValue) : Size(nValue, 0), rMapMode, MapMode(MapUnit::Map100thMM));
    return (bVertical ? aSize.Height() : aSize.Width()) * constMMPerLogical;
}

/** Converts a possibly fractional logical length to millimetres. */
double toMMLength(double nValue, const MapMode& rMapMode, bool bVertical)
{
    return toMM(basegfx::fround<tools::Long>(nValue), rMapMode, bVertical);
}

/** Millimetres per logical unit of a map mode in one direction.

    toMMLength() rounds the value to a whole logical unit before converting,
    which is right for widths (VCL records integral ones) but not for dash
    lengths: a line recorded in 1/100 mm units can have dash and gap lengths
    below one unit (0.4 and 0.45), which used to collapse to zero and turned
    the dashed line into a solid one.  The transform between two map modes is
    exact, so take its scale and convert the fractional length directly. */
double mmPerUnit(const MapMode& rMapMode, bool bVertical)
{
    const basegfx::B2DHomMatrix aTransform
        = OutputDevice::LogicToLogic(rMapMode, MapMode(MapUnit::Map100thMM));
    return (bVertical ? aTransform.get(1, 1) : aTransform.get(0, 0)) * constMMPerLogical;
}

/** OFD dash pattern of a VCL line.  The lengths stored in LineInfo are
    logical coordinates along the path; convert them with the map mode of the
    action so the pattern keeps the proportions VCL recorded. */
std::vector<double> lineDashPattern(const LineInfo& rLineInfo, const MapMode& rMapMode)
{
    if (rLineInfo.GetStyle() != LineStyle::Dash)
        return {};

    const std::vector<double> aSource = rLineInfo.GetDotDashArray();
    std::vector<double> aDashes;
    aDashes.reserve(aSource.size());
    const double nMMPerUnit = mmPerUnit(rMapMode, false);
    double nTotal = 0.0;
    for (const double nValue : aSource)
    {
        const double nMM = std::max(0.0, nValue * nMMPerUnit);
        aDashes.push_back(nMM);
        nTotal += nMM;
    }

    // A pattern whose entries are all zero would have no visible gap and OFD
    // would draw it as a solid line; leave the line solid in that case.
    if (!(nTotal > 0.0))
        return {};
    return aDashes;
}

/** OFD line cap of a VCL line.

    VCL keeps the end style of a line in its LineInfo and paints fat lines
    (the dashed ones among them) with that cap, so a dotted border with round
    ends must not become a butt capped dash pattern.  The line join is left at
    its default: LineInfo defaults to B2DLineJoin::Round, and mapping it would
    change every plain line of every document. */
LineCap lineCapOf(const LineInfo& rLineInfo)
{
    switch (rLineInfo.GetLineCap())
    {
        case css::drawing::LineCap_ROUND:
            return LineCap::Round;
        case css::drawing::LineCap_SQUARE:
            return LineCap::Square;
        case css::drawing::LineCap_BUTT:
        default:
            break;
    }
    return LineCap::Butt;
}

/** Device pixels per logical unit of a map mode on a device with rDPI.

    VCL converts a logical length to device pixels with the resolution of the
    device it draws on (ImplCalcMapResolution(): Map100thMM to inches, then the
    device DPI), so the same number of logical units is a different number of
    pixels at the recording resolution and at the 300 dpi replay buffer.  A
    MapPixel map mode is the exception: its pixels per unit is just the scale,
    because the unit itself is one device pixel. */
bool pixelsPerUnit(const MapMode& rMapMode, tools::Long nDPI, bool bVertical,
                   double& rPixelsPerUnit)
{
    if (nDPI <= 0)
        return false;
    const Fraction& rScale = bVertical ? rMapMode.GetScaleY() : rMapMode.GetScaleX();
    if (rScale.GetNumerator() == 0 || rScale.GetDenominator() == 0)
        return false;
    const double nScale
        = double(rScale.GetNumerator()) / double(rScale.GetDenominator());
    if (rMapMode.GetMapUnit() == MapUnit::MapPixel)
    {
        rPixelsPerUnit = nScale;
        return rPixelsPerUnit != 0.0;
    }
    const o3tl::Length eLength = MapToO3tlLength(rMapMode.GetMapUnit());
    if (eLength == o3tl::Length::invalid)
        return false;
    const auto [nMul, nDiv] = o3tl::getConversionMulDiv(eLength, o3tl::Length::in);
    if (nMul == 0 || nDiv == 0)
        return false;
    rPixelsPerUnit = double(nDPI) * double(nMul) / double(nDiv) * nScale;
    return rPixelsPerUnit != 0.0;
}

/** Rounds the way VCL's ImplLogicToPixel()/ImplPixelToLogic() do: half away
    from zero. */
tools::Long roundedLength(double nValue)
{
    return tools::Long(std::llround(nValue));
}

/** Destination size of an original-size MASK action, in the logical units of
    its recording map mode.

    MetaMaskAction stores the bitmap and its point but no size: VCL derives the
    size with OutputDevice::DrawMask(Point, Bitmap, Color), which converts the
    bitmap pixel size through the map mode of the device it is executed on
    (PixelToLogic()).  Replaying that action on the 300 dpi fallback buffer
    therefore uses the buffer resolution instead of the recording resolution
    and paints the mask several times too large.  The recorded DPI gives the
    size the recording device used; false means the resolution is unknown and
    the action has to keep its historical one-pixel-per-unit interpretation. */
bool maskLogicalSize(const Size& rPixelSize, const MapMode& rMapMode, tools::Long nDPIX,
                     tools::Long nDPIY, Size& rLogicalSize)
{
    double nPixelsX = 0.0;
    double nPixelsY = 0.0;
    if (!pixelsPerUnit(rMapMode, nDPIX, false, nPixelsX)
        || !pixelsPerUnit(rMapMode, nDPIY, true, nPixelsY))
        return false;
    rLogicalSize = Size(roundedLength(double(rPixelSize.Width()) / nPixelsX),
                        roundedLength(double(rPixelSize.Height()) / nPixelsY));
    return rLogicalSize.Width() > 0 && rLogicalSize.Height() > 0;
}

/** Source crop and visible destination fractions of a BMPSCALEPART action.

    OutputDevice::AdjustTwoRect() does not scale the destination box linearly
    when the source rectangle reaches beyond the bitmap.  It works in device
    pixels, keeps the source pixels that the bitmap covers, and recomputes the
    destination box with the factor (dest - 1) / (src - 1) because the pixel
    ranges are inclusive.  Mirroring first maps the source to the mirrored
    coordinate system, so the same formula gives the visible part of a flipped
    image.  The fractions are relative to the destination box the action
    records (left to right for a mirrored box too). */
struct ScalePartCrop
{
    /// Pixels of the original (unmirrored) bitmap that stay visible.
    tools::Rectangle source;
    double startX = 0.0;
    double endX = 1.0;
    double startY = 0.0;
    double endY = 1.0;
};

bool adjustScalePartCrop(const Size& rBitmapSize, const Point& rSrcPoint, const Size& rSrcSize,
                         double nDestWidthPixels, double nDestHeightPixels, bool bFlipX,
                         bool bFlipY, ScalePartCrop& rCrop)
{
    if (nDestWidthPixels <= 0.0 || nDestHeightPixels <= 0.0)
        return false;

    tools::Long nSrcX = rSrcPoint.X();
    tools::Long nSrcY = rSrcPoint.Y();
    const tools::Long nSrcWidth = rSrcSize.Width();
    const tools::Long nSrcHeight = rSrcSize.Height();
    if (bFlipX)
        nSrcX = rBitmapSize.Width() - nSrcX - nSrcWidth;
    if (bFlipY)
        nSrcY = rBitmapSize.Height() - nSrcY - nSrcHeight;

    tools::Rectangle aCrop(Point(nSrcX, nSrcY), Size(nSrcWidth, nSrcHeight));
    aCrop.Intersection(tools::Rectangle(Point(0, 0), rBitmapSize));
    if (aCrop.IsEmpty())
        return false;

    // AdjustTwoRect recomputes both axes when any side is outside the bitmap.
    const double fFactorX
        = nSrcWidth > 1 ? (nDestWidthPixels - 1.0) / (nSrcWidth - 1.0) : 0.0;
    const double fFactorY
        = nSrcHeight > 1 ? (nDestHeightPixels - 1.0) / (nSrcHeight - 1.0) : 0.0;
    const double nDstX1 = std::round(fFactorX * (aCrop.Left() - nSrcX));
    const double nDstX2 = std::round(fFactorX * (aCrop.Right() - nSrcX));
    const double nDstY1 = std::round(fFactorY * (aCrop.Top() - nSrcY));
    const double nDstY2 = std::round(fFactorY * (aCrop.Bottom() - nSrcY));

    rCrop.startX = std::clamp(nDstX1 / nDestWidthPixels, 0.0, 1.0);
    rCrop.endX = std::clamp((nDstX2 + 1.0) / nDestWidthPixels, 0.0, 1.0);
    rCrop.startY = std::clamp(nDstY1 / nDestHeightPixels, 0.0, 1.0);
    rCrop.endY = std::clamp((nDstY2 + 1.0) / nDestHeightPixels, 0.0, 1.0);

    tools::Long nLeft = aCrop.Left();
    tools::Long nTop = aCrop.Top();
    tools::Long nRight = aCrop.Right();
    tools::Long nBottom = aCrop.Bottom();
    if (bFlipX)
    {
        const tools::Long nMirroredLeft = rBitmapSize.Width() - 1 - nRight;
        nRight = rBitmapSize.Width() - 1 - nLeft;
        nLeft = nMirroredLeft;
    }
    if (bFlipY)
    {
        const tools::Long nMirroredTop = rBitmapSize.Height() - 1 - nBottom;
        nBottom = rBitmapSize.Height() - 1 - nTop;
        nTop = nMirroredTop;
    }
    rCrop.source = tools::Rectangle(Point(nLeft, nTop),
                                    Size(nRight - nLeft + 1, nBottom - nTop + 1));
    return true;
}

/** Fonts whose characters live in the private use area of a symbol encoding.

    Writer and Impress use OpenSymbol/StarSymbol for list bullets and for
    symbol characters, VCL substitutes the legacy Adobe face "Symbol" with the
    installed OpenSymbol/StarSymbol, and documents imported from the binary
    formats keep Windows symbol faces such as Wingdings or Webdings.  Those
    faces carry glyphs at the private use code points of the Adobe Symbol
    encoding (U+F020..U+F0FF) that no other font has.  The character set a font
    was recorded with is the most reliable marker; the face names cover the runs
    that were recorded without one (a PUA run of a text box is recorded with
    RTL_TEXTENCODING_DONTKNOW). */
bool isSymbolFace(const vcl::Font& rFont)
{
    if (rFont.GetCharSet() == RTL_TEXTENCODING_SYMBOL)
        return true;
    static constexpr std::u16string_view aFamilies[] = {
        u"opensymbol",        u"starsymbol",   u"symbol",        u"symbolmt",
        u"symbolstd",         u"symbolpsmt",   u"wingdings",     u"wingdings 2",
        u"wingdings 3",       u"webdings",     u"zapfdingbats",   u"monotype sorts",
        u"bookshelf symbol 7", u"mt extra",
    };
    const OUString aFamily = rFont.GetFamilyName().trim();
    for (const std::u16string_view aName : aFamilies)
        if (aFamily.equalsIgnoreAsciiCase(aName))
            return true;
    return false;
}

/** True when the run contains a private use glyph of a symbol encoding. */
bool hasSymbolGlyph(const OUString& rText)
{
    for (sal_Int32 i = 0; i < rText.getLength(); ++i)
    {
        const sal_Unicode cChar = rText[i];
        if (cChar >= 0xf000 && cChar <= 0xf0ff)
            return true;
    }
    return false;
}

/** True when a run has to be exported as glyph outlines.

    Such a run is drawn with a symbol face and contains at least one private use
    symbol glyph.  The OFD package does not embed fonts, so a reader has to find
    the face itself, and without it the code point has no glyph in any common
    font: a Wingdings bullet (U+F06C) or a checkmark (U+F0FC) of an imported
    document simply disappears.  The outlines of the recording side keep the
    symbol visible and in place, and a bullet is decoration rather than
    searchable text.  Ordinary text of the same face (a Latin run recorded with
    OpenSymbol, the U+2022/U+25AA bullets of current Writer) keeps its text
    object. */
bool isSymbolGlyphRun(const vcl::Font& rFont, const OUString& rText)
{
    return isSymbolFace(rFont) && hasSymbolGlyph(rText);
}

/** True when every glyph of a run has the shape of the font's replacement
    glyph.  The shapes are compared by size, because the glyphs of a run sit at
    different positions; a real symbol glyph never has the size of the box a font
    draws for a code point it does not have. */
bool onlyReplacementGlyphs(const std::vector<basegfx::B2DPolyPolygon>& rGlyphs,
                           const basegfx::B2DPolyPolygon& rReplacement)
{
    constexpr double constTolerance = 0.5; // device units (1/100 mm)
    if (rGlyphs.empty() || !rReplacement.count())
        return false;
    for (const auto& rGlyph : rGlyphs)
    {
        if (rGlyph.count() != rReplacement.count())
            return false;
        for (sal_uInt32 i = 0; i < rGlyph.count(); ++i)
        {
            const basegfx::B2DRange aGlyph(rGlyph.getB2DPolygon(i).getB2DRange());
            const basegfx::B2DRange aReplacement(rReplacement.getB2DPolygon(i).getB2DRange());
            if (std::abs(aGlyph.getWidth() - aReplacement.getWidth()) > constTolerance
                || std::abs(aGlyph.getHeight() - aReplacement.getHeight()) > constTolerance)
                return false;
        }
    }
    return true;
}

/** Font with its height expressed in 1/100 mm.

    VCL interprets a font height as a logical coordinate of the output device
    (see OutputDevice::ImplLogicToDevicePixel), so the metafile records the
    point size in the unit of its map mode.  Writer records the page in twips,
    which is why a 14 pt font is stored as 280; using the number directly as
    1/100 mm would make the text about 43 % of its real size. */
vcl::Font fontToMM(const vcl::Font& rFont, const MapMode& rMapMode)
{
    vcl::Font aFont(rFont);
    aFont.SetFontSize(OutputDevice::LogicToLogic(
        rFont.GetFontSize(), rMapMode, MapMode(MapUnit::Map100thMM)));
    return aFont;
}

/** The horizontal character scaling recorded in a font.

    VCL keeps the requested average width of a font in the width of its size
    (Font::GetAverageFontWidth() is Font::GetFontSize().Width()); Writer's
    character scaling (RES_CHRATR_SCALEW), EditEngine's proportional width and
    Writer's "shrink to fit" record the scaled width there.  Outside Windows the
    width is the horizontal font size, and VCL stretches the glyphs by
    width / height (LogicalFontInstance::GetScale(), m_nAveWidthFactor is 1);
    drawinglayer computes the same relation in getVclFontFromFontAttribute()
    and calls it FontScaleX.  Both the recorded font size and the OFD Size are
    converted through the map mode, so width / height also carries an
    anisotropic map mode.

    On Windows the average width is expressed in units of the average character
    width of the face, so the natural width has to be measured like the PDF
    export does.  OFD draws the glyphs from the font itself, so the ratio is
    written as HScale; the advances of the run already carry the scaled widths
    and stay untouched. */
double charScaleOf(const vcl::Font& rFont)
{
    if (rFont.GetAverageFontWidth() == 0)
        return 1.0;
    double nScale = 1.0;
#ifdef _WIN32
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
    vcl::Font aUnscaled(rFont);
    aUnscaled.SetAverageFontWidth(0);
    const tools::Long nNaturalWidth = aDevice->GetFontMetric(aUnscaled).GetAverageFontWidth();
    if (nNaturalWidth == 0)
        return 1.0;
    nScale = static_cast<double>(rFont.GetAverageFontWidth()) / static_cast<double>(nNaturalWidth);
#else
    const double nHeight = std::abs(static_cast<double>(rFont.GetFontSize().Height()));
    if (nHeight <= 0.0)
        return 1.0;
    nScale = static_cast<double>(rFont.GetAverageFontWidth()) / nHeight;
#endif
    if (!std::isfinite(nScale) || nScale <= 0.0)
        return 1.0;
    // A damaged font size can report an unusable width; no document uses such
    // an extreme scale, and HScale must stay positive.
    nScale = std::clamp(nScale, 0.01, 100.0);
    // Normal text keeps the OFD default and writes no attribute.
    return std::abs(nScale - 1.0) < 1e-4 ? 1.0 : nScale;
}

/** The part of a string that decides whether a reader can draw the run with a
    font of its own: Chinese, Japanese and Korean characters, full width forms
    and the CJK compatibility ideographs. */
bool hasCjkCharacter(const OUString& rText)
{
    for (sal_Int32 i = 0; i < rText.getLength(); ++i)
    {
        const sal_Unicode cChar = rText[i];
        if ((cChar >= 0x1100 && cChar <= 0x11ff) // Hangul Jamo
            || (cChar >= 0x2e80 && cChar <= 0xa4cf) // radicals, kana, CJK, Yi
            || (cChar >= 0xac00 && cChar <= 0xd7af) // Hangul syllables
            || (cChar >= 0xf900 && cChar <= 0xfaff) // compatibility ideographs
            || (cChar >= 0xfe30 && cChar <= 0xfe4f) // compatibility forms
            || (cChar >= 0xff00 && cChar <= 0xff60)) // full width forms
            return true;
    }
    return false;
}

/** Family name written to PublicRes.xml.

    A vcl::Font does not have to carry a family name.  drawinglayer builds the
    fonts of chart, diagram and theme text from a FontAttribute whose family can
    be empty (getVclFontFromFontAttribute()), metafiles of other producers can
    record a font without one and an OFD input whose PublicRes has no FontName
    gives an unnamed font on the reading side.  An empty FontName makes readers
    pick a font of their own choice, so such a run is exported with a family a
    reader can be expected to have installed.  A recorded family name is always
    written unchanged: the fallback only fills in what is missing.

    A style name ("Bold", "Italic") is not a family and cannot stand in for
    one, so after the family name the generic family of the recording decides
    between a serif face, a monospaced face and the sans serif default; the
    characters of the run decide whether a CJK family is the better guess. */
OUString familyNameOf(const vcl::Font& rFont, const OUString& rText)
{
    const OUString aFamily = rFont.GetFamilyName().trim();
    if (!aFamily.isEmpty())
        return aFamily;
    const bool bCjk = hasCjkCharacter(rText);
    switch (rFont.GetFamilyType())
    {
        case FAMILY_MODERN:
            return bCjk ? u"Noto Sans Mono CJK SC"_ustr : u"DejaVu Sans Mono"_ustr;
        case FAMILY_ROMAN:
            return bCjk ? u"Noto Serif CJK SC"_ustr : u"DejaVu Serif"_ustr;
        default:
            return bCjk ? u"Noto Sans CJK SC"_ustr : OUString(fallbackFontFamily);
    }
}

/** Converts a VCL DX array (cumulative character positions) into the per
    character advances of OFD's DeltaX.  The last entry of a DX array is the
    right edge of the last character, so the differences cover every character
    including the last one. */
std::vector<double> toAdvances(const std::vector<double>& rPositions, double nUnitMM)
{
    std::vector<double> aAdvances(rPositions.size());
    double nPrevious = 0.0;
    for (size_t i = 0; i < rPositions.size(); ++i)
    {
        const double nPosition = rPositions[i] * nUnitMM;
        aAdvances[i] = nPosition - nPrevious;
        nPrevious = nPosition;
    }
    return aAdvances;
}

/** The code point of a string that holds exactly one character. */
sal_uInt32 firstCodePoint(const OUString& rCharacter)
{
    sal_uInt32 nCodePoint = rCharacter[0];
    if (rCharacter.getLength() > 1 && nCodePoint >= 0xd800 && nCodePoint <= 0xdbff)
        nCodePoint = 0x10000 + ((nCodePoint - 0xd800) << 10) + (rCharacter[1] - 0xdc00);
    return nCodePoint;
}

/** Characters that really occupy no horizontal space.

    A zero advance alone does not mean that: HarfBuzz shapes a ligature into a
    single glyph of which VCL reports the advance only on the first character
    and 0 on the following ones.  So combining marks, format characters (zero
    width space, joiners, bidi controls, soft hyphen) and control characters
    are the only ones whose zero advance has to be kept. */
bool isZeroWidthCharacter(sal_uInt32 nCodePoint)
{
    switch (u_charType(static_cast<UChar32>(nCodePoint)))
    {
        case U_NON_SPACING_MARK: // combining marks, variation selectors
        case U_ENCLOSING_MARK:
        case U_FORMAT_CHAR:
        case U_CONTROL_CHAR:
        case U_LINE_SEPARATOR:
        case U_PARAGRAPH_SEPARATOR:
            return true;
        default:
            return false;
    }
}

/** Start index of every grapheme cluster of a run, in characters.

    rCharacters holds one entry per code point (surrogate pairs are merged), so
    the UTF-16 offsets the break iterator returns are mapped back to character
    indices.  The same grapheme cell segmentation VCL uses for a DX array
    (CommonSalLayout::GetCharWidths(), CharacterIteratorMode::SKIPCELL) is used,
    so that a character sequence the recording shaped as one cluster stays one
    cluster here. */
std::vector<size_t>
graphemeClusterStarts(const OUString& rText, const std::vector<OUString>& rCharacters,
                      const css::uno::Reference<css::i18n::XBreakIterator>& rBreakIterator)
{
    std::vector<size_t> aStarts;
    if (!rBreakIterator.is() || rCharacters.empty())
        return aStarts;
    const css::lang::Locale aLocale;
    sal_Int32 nOffset = 0;
    sal_Int32 nBoundary = 0;
    sal_Int32 nDone = 0;
    for (size_t i = 0; i < rCharacters.size(); ++i)
    {
        if (nOffset >= nBoundary)
        {
            aStarts.push_back(i);
            nBoundary = rBreakIterator->nextCharacters(
                rText, nOffset, aLocale, css::i18n::CharacterIteratorMode::SKIPCELL, 1, nDone);
            if (nBoundary <= nOffset)
                nBoundary = rText.getLength();
        }
        nOffset += rCharacters[i].getLength();
    }
    return aStarts;
}

/** Splits the advance of a ligature glyph over the grapheme clusters it covers.

    VCL reports the advance of a shaped glyph once: CommonSalLayout::GetCharWidths()
    distributes a ligature such as ffi over the grapheme clusters it covers with
    HarfBuzz ligature carets, so a recorded DX array normally already has one
    advance per grapheme cluster.  Only when several zero-advance grapheme
    clusters follow one recorded advance is the glyph still a whole ligature in
    the metafile; its advance is then shared between those clusters in
    proportion to their measured widths.

    Characters of one grapheme cluster (a decomposed Hangul syllable, an emoji
    with a skin tone modifier, a base character with combining marks) keep the
    advances VCL recorded: the first character carries the advance of the glyph
    and the rest stay 0, so the reader can shape the cluster together.  A zero
    advance at the very start of a run stays 0 as well: no width is invented, so
    the recorded total width and the position of every following cluster are
    preserved. */
void distributeLigatureAdvances(
    const OUString& rText, const std::vector<OUString>& rCharacters,
    std::vector<double>& rAdvances, const OutputDevice& rDevice,
    const css::uno::Reference<css::i18n::XBreakIterator>& rBreakIterator)
{
    // A right-to-left run can have negative advances; its glyph order is not
    // handled here, so leave such a run exactly as VCL recorded it.
    if (std::any_of(rAdvances.begin(), rAdvances.end(),
                    [](double nAdvance) { return nAdvance < 0.0; }))
        return;

    const size_t nCount = std::min(rCharacters.size(), rAdvances.size());
    if (!nCount)
        return;

    // Without a break iterator every character is a cluster of its own, which
    // keeps the ligature branch below working for callers outside of an office
    // process.
    std::vector<size_t> aStarts = graphemeClusterStarts(rText, rCharacters, rBreakIterator);
    // Ignore boundaries of characters the caller has no advance for, and fall
    // back to one character per cluster when the segmentation does not start at
    // the beginning of the run.
    while (!aStarts.empty() && aStarts.back() >= nCount)
        aStarts.pop_back();
    if (aStarts.empty() || aStarts.front() != 0)
    {
        aStarts.resize(nCount);
        for (size_t i = 0; i < nCount; ++i)
            aStarts[i] = i;
    }
    aStarts.push_back(nCount);
    const size_t nClusters = aStarts.size() - 1;

    std::vector<sal_Int32> aOffsets(rCharacters.size(), 0);
    sal_Int32 nOffset = 0;
    for (size_t i = 0; i < rCharacters.size(); ++i)
    {
        aOffsets[i] = nOffset;
        nOffset += rCharacters[i].getLength();
    }

    std::vector<double> aClusterAdvances(nClusters, 0.0);
    std::vector<bool> aSpacingCluster(nClusters, false);
    for (size_t c = 0; c < nClusters; ++c)
    {
        for (size_t i = aStarts[c]; i < aStarts[c + 1]; ++i)
        {
            aClusterAdvances[c] += rAdvances[i];
            if (!isZeroWidthCharacter(firstCodePoint(rCharacters[i])))
                aSpacingCluster[c] = true;
        }
    }

    for (size_t c = 0; c < nClusters; ++c)
    {
        if (aClusterAdvances[c] <= 0.0)
            continue;

        // The following clusters without an advance of their own are the rest
        // of the same glyph.  Clusters of zero width characters (combining
        // marks, joiners, zero width spaces) are not spacings and never take a
        // share of the glyph.
        std::vector<size_t> aParts{ c };
        size_t nNext = c + 1;
        while (nNext < nClusters)
        {
            if (aClusterAdvances[nNext] != 0.0)
                break;
            if (aSpacingCluster[nNext])
                aParts.push_back(nNext);
            ++nNext;
        }

        if (aParts.size() > 1)
        {
            std::vector<double> aWidths(aParts.size(), 0.0);
            double nWidthSum = 0.0;
            for (size_t k = 0; k < aParts.size(); ++k)
            {
                const size_t nFirst = aStarts[aParts[k]];
                const size_t nLast = aStarts[aParts[k] + 1];
                const sal_Int32 nFrom = aOffsets[nFirst];
                const sal_Int32 nTo = nLast < aOffsets.size() ? aOffsets[nLast]
                                                              : rText.getLength();
                if (nTo > nFrom)
                    aWidths[k] = rDevice.GetTextWidth(rText.copy(nFrom, nTo - nFrom))
                                 * constMMPerLogical;
                nWidthSum += aWidths[k];
            }
            const double nGlyphWidth = aClusterAdvances[c];
            for (size_t k = 0; k < aParts.size(); ++k)
            {
                const size_t nFirst = aStarts[aParts[k]];
                const size_t nLast = aStarts[aParts[k] + 1];
                // The advance sits on the first character of the cluster so
                // that the cluster keeps its recorded position; the rest of
                // the cluster stays part of the same glyph.
                rAdvances[nFirst] = nWidthSum > 0.0
                                        ? nGlyphWidth * aWidths[k] / nWidthSum
                                        : nGlyphWidth / aParts.size();
                for (size_t i = nFirst + 1; i < nLast; ++i)
                    rAdvances[i] = 0.0;
            }
        }
        c = nNext - 1;
    }
}

/** Per UTF-16 unit advances of a run from the advances of its merged characters.

    A surrogate pair carries its advance on its first unit and 0 on the second
    one, which is the shape VCL records for a DX array of the same run. */
std::vector<double> toCodeUnitAdvances(const std::vector<OUString>& rCharacters,
                                       const std::vector<double>& rAdvances)
{
    std::vector<double> aResult;
    const size_t nCount = std::min(rCharacters.size(), rAdvances.size());
    for (size_t i = 0; i < nCount; ++i)
    {
        aResult.push_back(rAdvances[i]);
        for (sal_Int32 j = 1; j < rCharacters[i].getLength(); ++j)
            aResult.push_back(0.0);
    }
    return aResult;
}

basegfx::B2DRange toMM(const tools::Rectangle& rRect, const MapMode& rMapMode)
{
    const basegfx::B2DPoint aFirst = toMM(rRect.TopLeft(), rMapMode);
    const basegfx::B2DPoint aSecond
        = toMM(Point(rRect.Right() + 1, rRect.Bottom() + 1), rMapMode);
    return basegfx::B2DRange(std::min(aFirst.getX(), aSecond.getX()),
                             std::min(aFirst.getY(), aSecond.getY()),
                             std::max(aFirst.getX(), aSecond.getX()),
                             std::max(aFirst.getY(), aSecond.getY()));
}

/** The box a recorded destination point and size covers.

    A negative width or height mirrors the bitmap in place: VCL records
    `DrawBitmap( point, Size( -width, height ) )` for a horizontally mirrored
    picture and the pixels are mirrored into the box left of the point.  A
    tools::Rectangle stores an inclusive right edge, which loses one logical
    unit on a mirrored side, so the box is built from the open interval of the
    recording instead: [x, x+width) for a positive width and [x+width, x) for a
    negative one. */
basegfx::B2DRange toMMBox(const Point& rPoint, const Size& rSize, const MapMode& rMapMode)
{
    // The point carries the origin of the map mode (a module can shift it to
    // draw in page coordinates), a size never does.
    const basegfx::B2DPoint aPoint = toMM(rPoint, rMapMode);
    const double nWidth = toMM(rSize.Width(), rMapMode, false);
    const double nHeight = toMM(rSize.Height(), rMapMode, true);
    return basegfx::B2DRange(aPoint.getX() + std::min(0.0, nWidth),
                             aPoint.getY() + std::min(0.0, nHeight),
                             aPoint.getX() + std::max(0.0, nWidth),
                             aPoint.getY() + std::max(0.0, nHeight));
}

basegfx::B2DPolygon toMM(const tools::Polygon& rPolygon, const MapMode& rMapMode)
{
    const basegfx::B2DPolygon aSource(rPolygon.getB2DPolygon());
    basegfx::B2DPolygon aResult;
    const sal_uInt32 nCount = aSource.count();
    aResult.reserve(nCount);
    for (sal_uInt32 i = 0; i < nCount; ++i)
        aResult.append(toMM(roundedPoint(aSource.getB2DPoint(i)), rMapMode));
    if (aSource.areControlPointsUsed())
    {
        for (sal_uInt32 i = 0; i < nCount; ++i)
        {
            const basegfx::B2DPoint aPoint = aSource.getB2DPoint(i);
            const basegfx::B2DPoint aNext = aSource.getNextControlPoint(i);
            if (aNext != aPoint)
                aResult.setNextControlPoint(i, toMM(roundedPoint(aNext), rMapMode));
            const basegfx::B2DPoint aPrevious = aSource.getPrevControlPoint(i);
            if (aPrevious != aPoint)
                aResult.setPrevControlPoint(i, toMM(roundedPoint(aPrevious), rMapMode));
        }
    }
    if (aSource.isClosed() && nCount > 2)
        aResult.setClosed(true);
    return aResult;
}

basegfx::B2DPolyPolygon toMM(const tools::PolyPolygon& rPolyPolygon, const MapMode& rMapMode)
{
    basegfx::B2DPolyPolygon aResult;
    for (sal_uInt16 i = 0; i < rPolyPolygon.Count(); ++i)
        aResult.append(toMM(rPolyPolygon[i], rMapMode));
    return aResult;
}

basegfx::B2DPolyPolygon toMM(const vcl::Region& rRegion, const MapMode& rMapMode)
{
    basegfx::B2DPolyPolygon aResult;
    const basegfx::B2DPolyPolygon aRegion = rRegion.GetAsB2DPolyPolygon();
    for (const auto& rPolygon : aRegion)
    {
        basegfx::B2DPolygon aConverted;
        for (sal_uInt32 i = 0; i < rPolygon.count(); ++i)
            aConverted.append(toMM(roundedPoint(rPolygon.getB2DPoint(i)), rMapMode));
        if (aConverted.count() > 2)
        {
            aConverted.setClosed(true);
            aResult.append(aConverted);
        }
    }
    return aResult;
}

/** Page area that a rasterised operation really affects.

    A gradient, a hatch, a mask and an embedded EPS draw their own geometry.
    The clip that is active while they are recorded only limits that geometry;
    it is not the filled area.  Replaying the operation into an image has to use
    the geometry of the action, otherwise the image covers the whole clip (for
    example the complete chart area of a Calc chart). */
basegfx::B2DRange actionTargetRange(const MetaAction& rAction, const MapMode& rMapMode,
                                   tools::Long nDPIX = 0, tools::Long nDPIY = 0)
{
    switch (rAction.GetType())
    {
        case MetaActionType::GRADIENT:
            return toMM(static_cast<const MetaGradientAction&>(rAction).GetRect(), rMapMode);
        case MetaActionType::GRADIENTEX:
            return toMM(static_cast<const MetaGradientExAction&>(rAction).GetPolyPolygon(),
                        rMapMode)
                .getB2DRange();
        case MetaActionType::HATCH:
            return toMM(static_cast<const MetaHatchAction&>(rAction).GetPolyPolygon(), rMapMode)
                .getB2DRange();
        case MetaActionType::MASK:
        {
            const auto& rMask = static_cast<const MetaMaskAction&>(rAction);
            Size aSize = rMask.GetBitmap().GetSizePixel();
            Size aLogicalSize;
            if (maskLogicalSize(aSize, rMapMode, nDPIX, nDPIY, aLogicalSize))
                aSize = aLogicalSize;
            return toMMBox(rMask.GetPoint(), aSize, rMapMode);
        }
        case MetaActionType::MASKSCALE:
        {
            const auto& rMask = static_cast<const MetaMaskScaleAction&>(rAction);
            return toMM(tools::Rectangle(rMask.GetPoint(), rMask.GetSize()), rMapMode);
        }
        case MetaActionType::MASKSCALEPART:
        {
            const auto& rMask = static_cast<const MetaMaskScalePartAction&>(rAction);
            return toMM(tools::Rectangle(rMask.GetDestPoint(), rMask.GetDestSize()), rMapMode);
        }
        case MetaActionType::EPS:
        {
            const auto& rEps = static_cast<const MetaEPSAction&>(rAction);
            return toMM(tools::Rectangle(rEps.GetPoint(), rEps.GetSize()), rMapMode);
        }
        default:
            return {};
    }
}

std::vector<PathCommand> toCommands(const basegfx::B2DPolyPolygon& rPolyPolygon)
{
    std::vector<PathCommand> aCommands;
    const bool bCurves = rPolyPolygon.areControlPointsUsed();
    for (const auto& rPolygon : rPolyPolygon)
    {
        const sal_uInt32 nCount = rPolygon.count();
        if (nCount < 2)
            continue;
        PathCommand aMove;
        aMove.op = 'M';
        aMove.points[0] = rPolygon.getB2DPoint(0).getX();
        aMove.points[1] = rPolygon.getB2DPoint(0).getY();
        aCommands.push_back(aMove);
        const bool bClosed = rPolygon.isClosed();
        const sal_uInt32 nSegments = bClosed ? nCount : nCount - 1;
        for (sal_uInt32 i = 1; i <= nSegments; ++i)
        {
            const sal_uInt32 nIndex = i % nCount;
            const basegfx::B2DPoint aEnd = rPolygon.getB2DPoint(nIndex);
            if (bCurves && i < nCount && rPolygon.isNextControlPointUsed(i - 1))
            {
                const basegfx::B2DPoint aControl1 = rPolygon.getNextControlPoint(i - 1);
                const basegfx::B2DPoint aControl2 = rPolygon.getPrevControlPoint(nIndex);
                PathCommand aCurve;
                aCurve.op = 'B';
                aCurve.points[0] = aControl1.getX();
                aCurve.points[1] = aControl1.getY();
                aCurve.points[2] = aControl2.getX();
                aCurve.points[3] = aControl2.getY();
                aCurve.points[4] = aEnd.getX();
                aCurve.points[5] = aEnd.getY();
                aCommands.push_back(aCurve);
            }
            else
            {
                PathCommand aLine;
                aLine.op = 'L';
                aLine.points[0] = aEnd.getX();
                aLine.points[1] = aEnd.getY();
                aCommands.push_back(aLine);
            }
        }
        if (bClosed)
        {
            PathCommand aClose;
            aClose.op = 'C';
            aCommands.push_back(aClose);
        }
    }
    return aCommands;
}

bool isUsable(const basegfx::B2DRange& rRange)
{
    return rtl::math::isFinite(rRange.getMinX()) && rtl::math::isFinite(rRange.getMinY())
           && rtl::math::isFinite(rRange.getWidth()) && rtl::math::isFinite(rRange.getHeight())
           && rRange.getWidth() >= 0.0 && rRange.getHeight() >= 0.0;
}

Color toColor(const ::Color& rColor)
{
    Color aColor;
    if (rColor == COL_TRANSPARENT || rColor.GetAlpha() == 0)
        return aColor;
    aColor.visible = true;
    aColor.rgb.r = rColor.GetRed() / 255.0;
    aColor.rgb.g = rColor.GetGreen() / 255.0;
    aColor.rgb.b = rColor.GetBlue() / 255.0;
    aColor.alpha = rColor.GetAlpha() / 255.0;
    return aColor;
}

/** Colour of one gradient stop.

    VCL scales the colour channels with the intensity of the stop before it
    paints the bands (Gradient::DrawLinearGradientToMetafile(), including the
    integer truncation), and the alpha of the recorded colour is not part of
    that arithmetic at all: the transparency of a gradient comes from the
    object. */
Rgb gradientStopColor(const ::Color& rColor, sal_uInt16 nIntensity)
{
    Rgb aColor;
    aColor.r = double((sal_Int32(rColor.GetRed()) * nIntensity) / 100) / 255.0;
    aColor.g = double((sal_Int32(rColor.GetGreen()) * nIntensity) / 100) / 255.0;
    aColor.b = double((sal_Int32(rColor.GetBlue()) * nIntensity) / 100) / 255.0;
    return aColor;
}

/** Shading of a rectangular VCL gradient, in page millimetres.

    The rectangle is the one of the recorded action, converted to page
    millimetres before the geometry is derived.  VCL computes a gradient in
    device pixels: OutputDevice::DrawGradient() converts the recorded rectangle
    with ImplLogicToDevicePixel() before Gradient::GetBoundRect() and
    Gradient::DrawComplexGradient() see it.  An anisotropic map mode therefore
    scales the rectangle before its diagonal (the radial radius) or its axis
    (the linear/axial rotation) is derived.  Keeping the arithmetic in the
    logical units of the recording gave the radial radius only the X scale and
    rotated the axis in the wrong space; one unit below is 1/100 mm.

    The geometry follows what VCL paints into the converted rectangle:

    - LINEAR and AXIAL rotate the extent of the rectangle onto the gradient
      axis, so the ends of that axis are the rotated centre points of the top
      and the bottom edge of the expanded rectangle.
    - LINEAR has the start colour at the top and the end colour at the bottom.
      AXIAL mirrors the gradient: VCL halves the axis and exchanges the two
      colours, so both ends carry the end colour and the middle the start
      colour.
    - Border keeps the outer band in the colour of that end, which becomes the
      offset of the first stop (LINEAR) or of the outer stops (AXIAL).
    - RADIAL paints a circle whose diameter is the diagonal of the rectangle
      around the centre given by OfsX/OfsY; the start colour sits at the outer
      edge and the end colour in the centre.  Border shrinks the diameter.

    Returns false for a gradient OFD cannot express as a shading: a stepped one
    (the bands are part of its appearance), a style without a counterpart, or a
    geometry that is not usable. */
bool toGradient(const ::Gradient& rGradient, const tools::Rectangle& rRect,
                const MapMode& rMapMode, Gradient& rResult)
{
    const css::awt::GradientStyle eStyle = rGradient.GetStyle();
    const bool bLinear = eStyle == css::awt::GradientStyle::GradientStyle_LINEAR;
    const bool bAxial = eStyle == css::awt::GradientStyle::GradientStyle_AXIAL;
    const bool bRadial = eStyle == css::awt::GradientStyle::GradientStyle_RADIAL;
    if (!bLinear && !bAxial && !bRadial)
        return false;
    if (rGradient.GetSteps() != 0)
        return false;

    tools::Rectangle aRect(
        OutputDevice::LogicToLogic(rRect, rMapMode, MapMode(MapUnit::Map100thMM)));
    aRect.Normalize();
    if (aRect.IsEmpty())
        return false;

    const Rgb aStartColor
        = gradientStopColor(rGradient.GetStartColor(), rGradient.GetStartIntensity());
    const Rgb aEndColor
        = gradientStopColor(rGradient.GetEndColor(), rGradient.GetEndIntensity());

    if (bRadial)
    {
        const tools::Long nDiameter = tools::Long(
            0.5 + std::hypot(double(aRect.GetWidth()), double(aRect.GetHeight())));
        const tools::Long nBorder = tools::Long(rGradient.GetBorder()) * nDiameter / 100;
        const double nRadius = (nDiameter - nBorder) / 2.0;
        if (!(nRadius > 0.0))
            return false;
        const Point aCenter(
            aRect.Left() + aRect.GetWidth() * tools::Long(rGradient.GetOfsX()) / 100,
            aRect.Top() + aRect.GetHeight() * tools::Long(rGradient.GetOfsY()) / 100);
        rResult.kind = Gradient::Kind::Radial;
        rResult.startX = aCenter.X() * constMMPerLogical;
        rResult.startY = aCenter.Y() * constMMPerLogical;
        rResult.endX = rResult.startX;
        rResult.endY = rResult.startY;
        rResult.startRadius = 0.0;
        // The diameter is the diagonal of the already scaled page rectangle, so
        // a non-uniform map mode gets the circle VCL paints, not one stretched
        // by the X scale alone.
        rResult.endRadius = nRadius * constMMPerLogical;
        if (!(rResult.endRadius > 0.0))
            return false;
        rResult.stops = { { 0.0, aEndColor, 1.0 }, { 1.0, aStartColor, 1.0 } };
        rResult.extendStart = true;
        rResult.extendEnd = true;
        return true;
    }

    const Degree10 nAngle = rGradient.GetAngle() % 3600_deg10;
    const double fAngle = toRadians(nAngle);
    const double fCos = std::cos(fAngle);
    const double fSin = std::sin(fAngle);
    const double fWidth = aRect.GetWidth();
    const double fHeight = aRect.GetHeight();
    // Gradient::GetBoundRect(): the extent of the rotated rectangle, which is
    // the length of the gradient axis and of the bands across it.
    double fExtraX = fWidth * std::abs(fCos) + fHeight * std::abs(fSin);
    double fExtraY = fHeight * std::abs(fCos) + fWidth * std::abs(fSin);
    fExtraX = (fExtraX - fWidth) * 0.5 + 0.5;
    fExtraY = (fExtraY - fHeight) * 0.5 + 0.5;
    tools::Rectangle aBound(aRect);
    aBound.AdjustLeft(-tools::Long(fExtraX));
    aBound.AdjustRight(tools::Long(fExtraX));
    aBound.AdjustTop(-tools::Long(fExtraY));
    aBound.AdjustBottom(tools::Long(fExtraY));
    const double fBoundHeight = aBound.GetHeight();
    if (!(fBoundHeight > 0.0))
        return false;

    // The bands are painted in the unrotated space of the bound rect and turned
    // with Polygon::Rotate() around its centre; Y grows downwards, so a
    // positive angle turns the axis to the left.
    const Point aCenter = aRect.Center();
    const auto rotated = [&](const double nX, const double nY) {
        const double fX = nX - aCenter.X();
        const double fY = nY - aCenter.Y();
        const Point aPoint(basegfx::fround<tools::Long>(fCos * fX + fSin * fY + aCenter.X()),
                           basegfx::fround<tools::Long>(-(fSin * fX - fCos * fY) + aCenter.Y()));
        return basegfx::B2DPoint(aPoint.X() * constMMPerLogical,
                                 aPoint.Y() * constMMPerLogical);
    };
    const basegfx::B2DPoint aTop = rotated(aCenter.X(), aBound.Top());
    const basegfx::B2DPoint aBottom = rotated(aCenter.X(), aBound.Bottom());

    rResult.kind = Gradient::Kind::Axial;
    rResult.startX = aTop.getX();
    rResult.startY = aTop.getY();
    rResult.endX = aBottom.getX();
    rResult.endY = aBottom.getY();
    // Neither style paints beyond its outer edge; the padding only carries the
    // colour of the border band, which is the colour of the outermost stop.
    rResult.extendStart = true;
    rResult.extendEnd = true;

    const double fBorder = double(rGradient.GetBorder()) * fBoundHeight / 100.0;
    if (bLinear)
    {
        const double fStart = fBorder / fBoundHeight;
        if (fStart >= 1.0)
            rResult.stops = { { 0.0, aStartColor, 1.0 }, { 1.0, aStartColor, 1.0 } };
        else
            rResult.stops = { { fStart, aStartColor, 1.0 }, { 1.0, aEndColor, 1.0 } };
    }
    else
    {
        // VCL halves the axis and the border of an axial gradient, so both
        // halves span 0.5 of the axis and the border band is Border/200 wide.
        const double fBand = fBorder / 2.0 / fBoundHeight;
        if (fBand >= 0.5)
            rResult.stops = { { 0.0, aEndColor, 1.0 }, { 1.0, aEndColor, 1.0 } };
        else
            rResult.stops = { { fBand, aEndColor, 1.0 },
                              { 0.5, aStartColor, 1.0 },
                              { 1.0 - fBand, aEndColor, 1.0 } };
    }
    return true;
}

/// Rotation by nAngle; a local direction (1,0) maps to (cos, -sin) because the
/// page coordinate system has Y growing downwards.
basegfx::B2DHomMatrix rotationMatrix(double nAngle)
{
    const double nCos = std::cos(nAngle);
    const double nSin = std::sin(nAngle);
    basegfx::B2DHomMatrix aMatrix;
    aMatrix.set(0, 0, nCos);
    aMatrix.set(0, 1, nSin);
    aMatrix.set(1, 0, -nSin);
    aMatrix.set(1, 1, nCos);
    return aMatrix;
}

/** Vertical layout of a run: VCL records it with a vertical font and a line
    orientation of a quarter turn, so the advances run along the page Y axis and
    the glyphs of the run are turned by the font orientation.

    A vertical font without a quarter turn is not a vertical recording (the
    orientation is what makes the recorded run vertical) and keeps the
    horizontal mapping. */
bool isVerticalRun(const vcl::Font& rFont)
{
    return rFont.IsVertical() && (rFont.GetOrientation().get() % 900 == 0)
           && rFont.GetOrientation().get() != 0;
}

/** Normalised quarter turn of a VCL font orientation, in OFD degrees.

    VCL rotates clockwise in its Y down coordinate system, cairo (the OFD
    reader) counter-clockwise, so the two conventions differ in sign. */
int ofdAngle(Degree10 nOrientation)
{
    int nDegrees = -nOrientation.get() / 10;
    nDegrees %= 360;
    if (nDegrees < 0)
        nDegrees += 360;
    return nDegrees;
}

/** True when a character of a vertical run keeps its upright shape.  Characters
    with the Unicode vertical orientation U or Tu stay upright, everything else
    (Latin, digits, characters with a rotated vertical form) is drawn rotated.
    This mirrors GenericSalLayout::GetVerticalOrientation() in VCL. */
bool isUprightVerticalGlyph(sal_UCS4 nChar)
{
    const int32_t nOrientation = u_getIntPropertyValue(nChar, UCHAR_VERTICAL_ORIENTATION);
    return nOrientation == U_VO_UPRIGHT || nOrientation == U_VO_TRANSFORMED_UPRIGHT;
}

/** True when the first strong character of a run is a right to left one.  A
    run of neutral characters (digits, punctuation) keeps the direction of the
    paragraph, the same rule the Unicode bidi algorithm uses for a single run. */
bool isRtlText(const OUString& rText)
{
    for (sal_Int32 i = 0; i < rText.getLength();)
    {
        const sal_UCS4 nChar = rText.iterateCodePoints(&i);
        switch (u_charDirection(nChar))
        {
            case U_LEFT_TO_RIGHT:
            case U_LEFT_TO_RIGHT_EMBEDDING:
            case U_LEFT_TO_RIGHT_OVERRIDE:
                return false;
            case U_RIGHT_TO_LEFT:
            case U_RIGHT_TO_LEFT_ARABIC:
            case U_RIGHT_TO_LEFT_EMBEDDING:
            case U_RIGHT_TO_LEFT_OVERRIDE:
                return true;
            default:
                break;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Text decorations (underline, overline, strikeout, emphasis, shadow, relief)

/** One pixel of the resolution independent constants of the text decorations,
    in millimetres.

    Some decoration geometry is not derived from the font metrics but from hard
    coded pixel counts: VCL draws a wave line with `DPI/300` pixels, i.e. 1/300
    inch, and limits the small wave to three pixels, and the dash patterns are
    computed from the line thickness.  OFD is resolution independent, so those
    values keep the 1/300 inch pixel; the decoration metrics themselves use the
    resolution of the recording device (see PixelMetrics). */
constexpr double constTextLinePixelMM = 25.4 / 300.0;

/** Font metrics of one run in whole device pixels of the recording device.

    FontMetricData::ImplInitTextLineSize() derives the thickness, the offsets
    and the double line gap of the text decorations from the font metrics in
    whole device pixels, so the integers depend on the resolution the page was
    recorded on: a 720 dpi device (the reference device of the PDF export, and
    of the OFD recording since W1) computes `nMin2LineDY = 1 + 720/150 = 5`
    pixels for the minimum distance of a double underline where the historical
    300 dpi approximation assumed two.  The values are measured on a
    VirtualDevice of the same resolution with MapMode(MapPixel), the same way
    the recording device selected its font, so that the integers are the ones
    the recording used.  An invalid instance means the caller does not know the
    resolution; the millimetre formulas then keep the historical 300 dpi
    approximation. */
struct PixelMetrics
{
    tools::Long ascent = 0;
    tools::Long descent = 0;
    tools::Long dpiX = 0;
    tools::Long dpiY = 0;

    bool valid() const { return dpiX > 0 && dpiY > 0; }
    /// One device pixel of the recording device, in millimetres.
    double pixelMMY() const { return 25.4 / double(dpiY); }
};

/** Thickness and offsets of the text decorations of one font.

    Offsets are measured from the baseline and positive values point down the
    page, like the local coordinates of a text object.  FontMetric does not
    expose the decoration metrics, so the formulas of
    FontMetricData::ImplInitTextLineSize() and ImplInitAboveTextLineSize() are
    applied to the metrics: in whole device pixels of the recording device when
    rPixels is valid, in millimetres of the 1/300 inch pixel otherwise. */
struct TextLineMetrics
{
    double ascent = 0.0;
    double descent = 0.0;
    double leading = 0.0;
    /// Height of the emphasis mark area (25 % of the line height in VCL).
    double emphasisHeight = 0.0;

    double underlineSize = 0.0;
    double underlineOffset = 0.0;
    double boldUnderlineSize = 0.0;
    double boldUnderlineOffset = 0.0;
    double doubleUnderlineSize = 0.0;
    double doubleUnderlineOffset1 = 0.0;
    double doubleUnderlineOffset2 = 0.0;
    double waveSize = 0.0;
    double waveOffset = 0.0;
    /// Thickness of a wave line, in millimetres.
    double waveLineWidth = constTextLinePixelMM;

    double aboveUnderlineSize = 0.0;
    double aboveUnderlineOffset = 0.0;
    double aboveBoldUnderlineSize = 0.0;
    double aboveBoldUnderlineOffset = 0.0;
    double aboveDoubleUnderlineSize = 0.0;
    double aboveDoubleUnderlineOffset1 = 0.0;
    double aboveDoubleUnderlineOffset2 = 0.0;
    double aboveWaveSize = 0.0;
    double aboveWaveOffset = 0.0;

    double strikeoutSize = 0.0;
    double strikeoutOffset = 0.0;
    double boldStrikeoutSize = 0.0;
    double boldStrikeoutOffset = 0.0;
    double doubleStrikeoutSize = 0.0;
    double doubleStrikeoutOffset1 = 0.0;
    double doubleStrikeoutOffset2 = 0.0;
};

TextLineMetrics textLineMetrics(const FontMetric& rMetric, const vcl::Font& rFont,
                                const PixelMetrics& rPixels = PixelMetrics())
{
    TextLineMetrics aMetrics;
    double nAscent = std::abs(rMetric.GetAscent()) * constMMPerLogical;
    double nDescent = std::abs(rMetric.GetDescent()) * constMMPerLogical;

    // The metric of a font with an emphasis mark includes the emphasis area in
    // its ascent (or descent), see OutputDevice::ImplNewFont().  The
    // decoration offsets are relative to the real font metrics, so take the
    // emphasis area back out of the metric.
    const FontEmphasisMark eEmphasis = rFont.GetEmphasisMark();
    if ((eEmphasis & FontEmphasisMark::Style) != FontEmphasisMark::NONE)
    {
        if (eEmphasis & FontEmphasisMark::PosBelow)
            nDescent = std::max(0.0, (nDescent - 0.25 * nAscent) / 1.25);
        else
            nAscent = std::max(0.0, (nAscent - 0.25 * nDescent) / 1.25);
        aMetrics.emphasisHeight = 0.25 * (nAscent + nDescent);
    }
    aMetrics.ascent = nAscent;
    aMetrics.descent = nDescent;
    // ImplNewFont() also adds the emphasis area to the internal leading of a
    // mark above the text; the decoration offsets use the real leading.
    double nLeading = rMetric.GetInternalLeading() * constMMPerLogical;
    if ((eEmphasis & FontEmphasisMark::Style) != FontEmphasisMark::NONE
        && !(eEmphasis & FontEmphasisMark::PosBelow))
        nLeading = std::max(0.0, nLeading - aMetrics.emphasisHeight);
    aMetrics.leading = nLeading;

    // The descent the decoration metrics are derived from: VCL falls back to a
    // tenth of the ascent for fonts without a descent and clamps fonts whose
    // descent is too large for their ascent (#i55341#).
    double nDescentLines
        = nDescent > 0.0 ? nDescent : std::max(nAscent / 10.0, constTextLinePixelMM);
    if (3.0 * nDescentLines > nAscent)
        nDescentLines = std::max(nAscent / 3.0, constTextLinePixelMM);

    // Thickness of the straight lines and the offset of their centre from the
    // baseline.  The whole pixel values of the recording device are halved the
    // way VCL does it; the legacy branch keeps the millimetre formulas with the
    // historical 1/300 inch pixel.
    double nLineHeight = 0.0;
    double nLineHalf = 0.0;
    double nBoldLineHeight = 0.0;
    double nBoldLineHalf = 0.0;
    double nDoubleLineHeight = 0.0;
    double nDoubleLineGap = 0.0;
    double nDoubleLineGapHalf = 0.0;
    double nUnderlinePos = 0.0;
    double nMinLine = constTextLinePixelMM;
    if (rPixels.valid())
    {
        // FontMetricData::ImplInitTextLineSize() on the metrics of the
        // recording device, in whole device pixels.  The emphasis mark area is
        // part of the measured ascent (or descent) but not of the metrics the
        // formula works on, so it is taken out first.
        const double nPixelMM = rPixels.pixelMMY();
        nMinLine = nPixelMM;
        double nAscentPx = rPixels.ascent;
        double nDescentPx = rPixels.descent;
        if ((eEmphasis & FontEmphasisMark::Style) != FontEmphasisMark::NONE)
        {
            if (eEmphasis & FontEmphasisMark::PosBelow)
                nDescentPx = std::max(0.0, (nDescentPx - 0.25 * nAscentPx) / 1.25);
            else
                nAscentPx = std::max(0.0, (nAscentPx - 0.25 * nDescentPx) / 1.25);
        }
        const tools::Long nAscentPixels = tools::Long(std::lround(nAscentPx));
        tools::Long nDescentPixels = tools::Long(std::lround(nDescentPx));
        // ImplInitTextLineSize() uses the descent of the font instance as it is
        // for the underline offset, while the line thicknesses clamp it.
        const tools::Long nRawDescentPixels = nDescentPixels;
        if (nDescentPixels <= 0)
        {
            nDescentPixels = nAscentPixels / 10;
            if (!nDescentPixels)
                nDescentPixels = 1;
        }
        if (3 * nDescentPixels > nAscentPixels)
            nDescentPixels = nAscentPixels / 3;

        const tools::Long nLinePixels
            = std::max<tools::Long>(((nDescentPixels * 25) + 50) / 100, 1);
        nLineHeight = nLinePixels * nPixelMM;

        tools::Long nBoldLinePixels = ((nDescentPixels * 50) + 50) / 100;
        if (nBoldLinePixels == nLinePixels)
            ++nBoldLinePixels;
        nBoldLineHeight = nBoldLinePixels * nPixelMM;

        const tools::Long nDoubleLinePixels
            = std::max<tools::Long>(((nDescentPixels * 16) + 50) / 100, 1);
        // #117909#: the minimum distance of the two lines grows with the
        // resolution of the device, which is what made a six point double
        // underline collapse into one line at the assumed 300 dpi.
        const tools::Long nDoubleLineGapPixels
            = std::max<tools::Long>(nDoubleLinePixels, 1 + rPixels.dpiY / 150);
        nDoubleLineHeight = nDoubleLinePixels * nPixelMM;
        nDoubleLineGap = nDoubleLineGapPixels * nPixelMM;
        nDoubleLineGapHalf = std::max<tools::Long>(nDoubleLineGapPixels / 2, 1) * nPixelMM;

        // VCL derives the underline offset from the descent of the font
        // without the emphasis area (ImplInitTextLineSize() uses mnDescent),
        // so a mark below the text does not move the underline down.
        nUnderlinePos = ((nRawDescentPixels / 2) + 1) * nPixelMM;
    }
    else
    {
        // FontMetricData::ImplInitTextLineSize(), expressed in millimetres with
        // the historical 1/300 inch pixel.
        nLineHeight = std::max(nDescentLines * 0.25, constTextLinePixelMM);
        nLineHalf = nLineHeight / 2.0;
        nBoldLineHeight = std::max(nDescentLines * 0.5, nLineHeight + constTextLinePixelMM);
        nBoldLineHalf = nBoldLineHeight / 2.0;
        nDoubleLineHeight = std::max(nDescentLines * 0.16, constTextLinePixelMM);
        nDoubleLineGap = std::max(nDoubleLineHeight, 2.0 * constTextLinePixelMM);
        nDoubleLineGapHalf = nDoubleLineGap / 2.0;
        nUnderlinePos = nDescentLines / 2.0 + constTextLinePixelMM;
    }
    const double nStrikeoutPos = -std::max(0.0, nAscent - aMetrics.leading) / 3.0;

    aMetrics.underlineSize = nLineHeight;
    aMetrics.boldUnderlineSize = nBoldLineHeight;
    aMetrics.doubleUnderlineSize = nDoubleLineHeight;
    aMetrics.strikeoutSize = nLineHeight;
    aMetrics.boldStrikeoutSize = nBoldLineHeight;
    aMetrics.doubleStrikeoutSize = nDoubleLineHeight;
    if (rPixels.valid())
    {
        // VCL fills a rectangle whose top edge is the offset of the line; the
        // stroke of the OFD line sits on the centre of that rectangle, the
        // position the PDF export uses as well
        // (PDFWriterImpl::drawStraightTextLine() adds half a line thickness).
        aMetrics.underlineOffset = nUnderlinePos;
        aMetrics.boldUnderlineOffset = nUnderlinePos;
        aMetrics.doubleUnderlineOffset1
            = nUnderlinePos - nDoubleLineGapHalf - nDoubleLineHeight / 2.0;
        aMetrics.strikeoutOffset = nStrikeoutPos;
        aMetrics.boldStrikeoutOffset = nStrikeoutPos;
        aMetrics.doubleStrikeoutOffset1
            = nStrikeoutPos - nDoubleLineGapHalf - nDoubleLineHeight / 2.0;
    }
    else
    {
        // The historical millimetre path puts the stroke on the top edge of the
        // rectangle instead; it is kept unchanged for callers that do not know
        // the resolution of the recording device.
        aMetrics.underlineOffset = nUnderlinePos - nLineHalf;
        aMetrics.boldUnderlineOffset = nUnderlinePos - nBoldLineHalf;
        aMetrics.doubleUnderlineOffset1 = nUnderlinePos - nDoubleLineGapHalf - nDoubleLineHeight;
        aMetrics.strikeoutOffset = nStrikeoutPos - nLineHalf;
        aMetrics.boldStrikeoutOffset = nStrikeoutPos - nBoldLineHalf;
        aMetrics.doubleStrikeoutOffset1 = nStrikeoutPos - nDoubleLineGapHalf - nDoubleLineHeight;
    }
    aMetrics.doubleUnderlineOffset2
        = aMetrics.doubleUnderlineOffset1 + nDoubleLineGap + nDoubleLineHeight;
    aMetrics.doubleStrikeoutOffset2
        = aMetrics.doubleStrikeoutOffset1 + nDoubleLineGap + nDoubleLineHeight;
    // Wave lines of OutputDevice::ImplDrawWaveTextLine():
    // GetWavelineUnderlineSize() is a whole number of device pixels derived from
    // the raw descent (the HarfBuzz OS/2 metrics it prefers over that formula are
    // not exposed by FontMetric), the band is centred on the underline offset and
    // the line is DPI/300 pixels wide.
    if (rPixels.valid())
    {
        const double nPixelMM = rPixels.pixelMMY();
        // GetWavelineUnderlineSize() uses the raw descent of the font instance,
        // which does not include the emphasis area of a mark below the text.
        double nWaveDescent = rPixels.descent;
        if ((eEmphasis & FontEmphasisMark::Style) != FontEmphasisMark::NONE
            && (eEmphasis & FontEmphasisMark::PosBelow))
            nWaveDescent = std::max(0.0, (nWaveDescent - 0.25 * rPixels.ascent) / 1.25);
        const tools::Long nWaveDescentPixels = std::lround(nWaveDescent);
        tools::Long nWavePixels;
        if (nWaveDescentPixels < 6)
            nWavePixels = (nWaveDescentPixels == 1 || nWaveDescentPixels == 2)
                              ? nWaveDescentPixels
                              : 3;
        else
            nWavePixels = ((nWaveDescentPixels * 50) + 50) / 100;
        aMetrics.waveSize = std::max<tools::Long>(nWavePixels, 1) * nPixelMM;
        aMetrics.waveOffset = nUnderlinePos;
        aMetrics.waveLineWidth
            = std::max<tools::Long>(1, rPixels.dpiX / 300) * (25.4 / rPixels.dpiX);
    }
    else
    {
        // The historical millimetre path with the 1/300 inch pixel.
        aMetrics.waveSize = std::max(nDescentLines * 0.5, 3.0 * constTextLinePixelMM);
        aMetrics.waveOffset = nDescentLines / 2.0 + constTextLinePixelMM;
        aMetrics.waveLineWidth = constTextLinePixelMM;
    }

    // FontMetricData::ImplInitAboveTextLineSize(), expressed in millimetres.
    const double nAboveLeading = aMetrics.leading > 0.0
                                     ? aMetrics.leading
                                     : std::max(nAscent * 0.15, constTextLinePixelMM);
    const double nCeiling = -nAscent;
    aMetrics.aboveUnderlineSize = aMetrics.underlineSize;
    aMetrics.aboveUnderlineOffset = nCeiling + (nAboveLeading - aMetrics.underlineSize) / 2.0;
    aMetrics.aboveBoldUnderlineSize = aMetrics.boldUnderlineSize;
    aMetrics.aboveBoldUnderlineOffset
        = nCeiling + (nAboveLeading - aMetrics.boldUnderlineSize) / 2.0;
    aMetrics.aboveDoubleUnderlineSize = aMetrics.doubleUnderlineSize;
    aMetrics.aboveDoubleUnderlineOffset1
        = nCeiling + (nAboveLeading - 3.0 * aMetrics.doubleUnderlineSize) / 2.0;
    aMetrics.aboveDoubleUnderlineOffset2
        = nCeiling + (nAboveLeading + aMetrics.doubleUnderlineSize) / 2.0;
    aMetrics.aboveWaveSize = aMetrics.waveSize;
    aMetrics.aboveWaveOffset = nCeiling + nAboveLeading / 2.0;

    // Guard against degenerate metrics of broken fonts.
    aMetrics.underlineSize = std::max(aMetrics.underlineSize, nMinLine);
    aMetrics.boldUnderlineSize = std::max(aMetrics.boldUnderlineSize, nMinLine);
    aMetrics.doubleUnderlineSize = std::max(aMetrics.doubleUnderlineSize, nMinLine);
    aMetrics.strikeoutSize = std::max(aMetrics.strikeoutSize, nMinLine);
    aMetrics.boldStrikeoutSize = std::max(aMetrics.boldStrikeoutSize, nMinLine);
    aMetrics.doubleStrikeoutSize = std::max(aMetrics.doubleStrikeoutSize, nMinLine);
    return aMetrics;
}

/** Geometry of one decoration line of a text run. */
struct TextLineSpec
{
    enum class Kind
    {
        None,
        Straight,
        Wave,
        StrikeoutChar
    };

    Kind kind = Kind::None;
    /// Thickness of the line, in local millimetres.
    double size = 0.0;
    /// Distance of the line from the baseline, positive Y points down.  Two
    /// entries for the double line styles.
    std::vector<double> offsets;
    /// Dash pattern in local millimetres, empty for a solid line.
    std::vector<double> dashes;
    /// Peak to peak height of a wave line or the height of a strikeout mark.
    double height = 0.0;
    /// Width of one strikeout mark.
    double cell = 0.0;
    /// The marks of the slash/x strikeout are crossed.
    bool crossed = false;
};

/** Underline or overline geometry of one FontLineStyle. */
TextLineSpec textLineSpec(FontLineStyle eStyle, const TextLineMetrics& rMetrics, bool bAbove,
                          const PixelMetrics& rPixels = PixelMetrics())
{
    TextLineSpec aSpec;
    switch (eStyle)
    {
        case LINESTYLE_NONE:
        case LINESTYLE_DONTKNOW:
            return aSpec;
        case LINESTYLE_SINGLE:
        case LINESTYLE_DOTTED:
        case LINESTYLE_DASH:
        case LINESTYLE_LONGDASH:
        case LINESTYLE_DASHDOT:
        case LINESTYLE_DASHDOTDOT:
            aSpec.kind = TextLineSpec::Kind::Straight;
            aSpec.size = bAbove ? rMetrics.aboveUnderlineSize : rMetrics.underlineSize;
            aSpec.offsets.push_back(bAbove ? rMetrics.aboveUnderlineOffset
                                           : rMetrics.underlineOffset);
            break;
        case LINESTYLE_BOLD:
        case LINESTYLE_BOLDDOTTED:
        case LINESTYLE_BOLDDASH:
        case LINESTYLE_BOLDLONGDASH:
        case LINESTYLE_BOLDDASHDOT:
        case LINESTYLE_BOLDDASHDOTDOT:
            aSpec.kind = TextLineSpec::Kind::Straight;
            aSpec.size = bAbove ? rMetrics.aboveBoldUnderlineSize : rMetrics.boldUnderlineSize;
            aSpec.offsets.push_back(bAbove ? rMetrics.aboveBoldUnderlineOffset
                                           : rMetrics.boldUnderlineOffset);
            break;
        case LINESTYLE_DOUBLE:
            aSpec.kind = TextLineSpec::Kind::Straight;
            aSpec.size = bAbove ? rMetrics.aboveDoubleUnderlineSize
                                : rMetrics.doubleUnderlineSize;
            aSpec.offsets.push_back(bAbove ? rMetrics.aboveDoubleUnderlineOffset1
                                           : rMetrics.doubleUnderlineOffset1);
            aSpec.offsets.push_back(bAbove ? rMetrics.aboveDoubleUnderlineOffset2
                                           : rMetrics.doubleUnderlineOffset2);
            break;
        case LINESTYLE_SMALLWAVE:
        case LINESTYLE_WAVE:
        case LINESTYLE_BOLDWAVE:
        case LINESTYLE_DOUBLEWAVE:
        {
            aSpec.kind = TextLineSpec::Kind::Wave;
            // OutputDevice::ImplDrawWaveTextLine() works in whole device pixels:
            // the wave height is GetWavelineUnderlineSize(), the line width is
            // DPI/300 pixels and the two waves of a double wave are placed by
            // the integer arithmetic below.  A device without a known
            // resolution keeps the historical 1/300 inch pixel.
            const bool bDouble = eStyle == LINESTYLE_DOUBLEWAVE;
            const bool bBold = eStyle == LINESTYLE_BOLDWAVE;
            const double nPixel = rPixels.valid() ? rPixels.pixelMMY() : constTextLinePixelMM;
            const double nLineWidth
                = (bBold ? 2.0 : 1.0) * std::max(rMetrics.waveLineWidth / nPixel, 1.0);
            aSpec.size = nLineWidth * nPixel;
            double nWave
                = (bAbove ? rMetrics.aboveWaveSize : rMetrics.waveSize) / nPixel;
            nWave = std::max(nWave, 1.0);
            if (eStyle == LINESTYLE_SMALLWAVE && nWave > 3.0)
                nWave = 3.0;
            // The line width as a height in pixels; the horizontal and vertical
            // resolutions of a device can differ.  ImplDrawWaveTextLine() divides
            // with whole pixels.
            const double nLineWidthHeight
                = rPixels.valid()
                      ? std::floor(((nLineWidth * rPixels.dpiX) + (rPixels.dpiY / 2))
                                   / rPixels.dpiY)
                      : nLineWidth;
            const double nOffset = bAbove ? rMetrics.aboveWaveOffset : rMetrics.waveOffset;
            if (bDouble)
            {
                const double nOrg = nWave;
                nWave = std::floor(nOrg / 3.0);
                if (nWave < 2.0)
                    nWave = nOrg > 1.0 ? 2.0 : 1.0;
                double nDY = nOrg - 2.0 * nWave;
                if (nDY < nLineWidthHeight)
                    nDY = nLineWidthHeight;
                double nDY2 = std::floor(nDY / 2.0);
                if (nDY2 < 1.0)
                    nDY2 = 1.0;
                // The two bands start at the top edge of the first wave and are
                // separated by the line width plus the remaining space.
                const double nTop = nOffset - (nOrg / 2.0 + nLineWidthHeight - nDY2) * nPixel;
                aSpec.height = nWave * nPixel;
                aSpec.offsets.push_back(nTop + aSpec.height / 2.0);
                aSpec.offsets.push_back(nTop + (nLineWidthHeight + nDY + nWave / 2.0) * nPixel);
            }
            else
            {
                // A bold wave is not moved by half of its line width (VCL keeps
                // its centre).
                const double nTop
                    = nOffset - (nWave / 2.0 + (bBold ? 0.0 : nLineWidthHeight / 2.0)) * nPixel;
                aSpec.height = nWave * nPixel;
                aSpec.offsets.push_back(nTop + aSpec.height / 2.0);
            }
            break;
        }
        default:
            break;
    }

    // VCL paints the dashes as filled rectangles: a dash is one line thickness
    // long and the gap of a dotted line is one thickness as well; the dash and
    // gap lengths of the other styles are 1/0.5 mm (2/1 mm for the long dash)
    // with the minimums of OutputDevice::ImplDrawStraightTextLine().
    const double nSize = std::max(aSpec.size, constTextLinePixelMM);
    switch (eStyle)
    {
        case LINESTYLE_DOTTED:
        case LINESTYLE_BOLDDOTTED:
            aSpec.dashes = { nSize, nSize };
            break;
        case LINESTYLE_DASH:
        case LINESTYLE_BOLDDASH:
            aSpec.dashes = { std::max(1.0, 4.0 * nSize), std::max(0.5, 1.5 * nSize) };
            break;
        case LINESTYLE_LONGDASH:
        case LINESTYLE_BOLDLONGDASH:
            aSpec.dashes = { std::max(2.0, 6.0 * nSize), std::max(1.0, 2.0 * nSize) };
            break;
        case LINESTYLE_DASHDOT:
        case LINESTYLE_BOLDDASHDOT:
            aSpec.dashes = { nSize, nSize, std::max(1.0, 4.0 * nSize), nSize };
            break;
        case LINESTYLE_DASHDOTDOT:
        case LINESTYLE_BOLDDASHDOTDOT:
            aSpec.dashes = { nSize, nSize, nSize, nSize, std::max(1.0, 4.0 * nSize), nSize };
            break;
        default:
            break;
    }
    return aSpec;
}

/** Strikeout geometry of one FontStrikeout. */
TextLineSpec strikeoutSpec(FontStrikeout eStyle, const TextLineMetrics& rMetrics)
{
    TextLineSpec aSpec;
    switch (eStyle)
    {
        case STRIKEOUT_NONE:
        case STRIKEOUT_DONTKNOW:
            return aSpec;
        case STRIKEOUT_SINGLE:
            aSpec.kind = TextLineSpec::Kind::Straight;
            aSpec.size = rMetrics.strikeoutSize;
            aSpec.offsets.push_back(rMetrics.strikeoutOffset);
            break;
        case STRIKEOUT_BOLD:
            aSpec.kind = TextLineSpec::Kind::Straight;
            aSpec.size = rMetrics.boldStrikeoutSize;
            aSpec.offsets.push_back(rMetrics.boldStrikeoutOffset);
            break;
        case STRIKEOUT_DOUBLE:
            aSpec.kind = TextLineSpec::Kind::Straight;
            aSpec.size = rMetrics.doubleStrikeoutSize;
            aSpec.offsets.push_back(rMetrics.doubleStrikeoutOffset1);
            aSpec.offsets.push_back(rMetrics.doubleStrikeoutOffset2);
            break;
        case STRIKEOUT_SLASH:
        case STRIKEOUT_X:
            // VCL draws a text of '/' or 'X' glyphs over the run.  OFD text can
            // not carry a second glyph run without duplicating the text, so the
            // marks become diagonal strokes in the character cells.
            aSpec.kind = TextLineSpec::Kind::StrikeoutChar;
            aSpec.size = rMetrics.strikeoutSize;
            aSpec.offsets.push_back(rMetrics.strikeoutOffset);
            aSpec.height = std::max(rMetrics.ascent + rMetrics.descent, 1.0);
            aSpec.cell = aSpec.height * (eStyle == STRIKEOUT_X ? 0.6 : 0.5);
            aSpec.crossed = eStyle == STRIKEOUT_X;
            break;
        default:
            break;
    }
    return aSpec;
}

basegfx::B2DPolygon straightTextLine(double nFrom, double nTo, double nY)
{
    basegfx::B2DPolygon aLine;
    aLine.append(basegfx::B2DPoint(nFrom, nY));
    aLine.append(basegfx::B2DPoint(nTo, nY));
    return aLine;
}

/** Triangle wave as VCL draws it: a diagonal over the wave height, a short
    plateau, the opposite diagonal and another plateau.  nY is the centre of
    the wave. */
/** Triangle wave as VCL draws it: a diagonal over the wave height, a short
    plateau, the opposite diagonal and another plateau.  nY is the centre of
    the wave, nPixel the size of one device pixel of the recording, which the
    wave lengths are counted in. */
basegfx::B2DPolygon waveTextLine(double nFrom, double nTo, double nY, double nHeight,
                                 double nPixel)
{
    const double nPlateau = 2.0 * nPixel;
    if (nHeight + 1e-9 < 2.0 * nPixel)
        return straightTextLine(nFrom, nTo, nY);
    const double nTop = nY - nHeight / 2.0;
    const double nBottom = nY + nHeight / 2.0;
    basegfx::B2DPolygon aLine;
    double x = nFrom;
    double y = nBottom;
    bool bUp = true;
    aLine.append(basegfx::B2DPoint(x, y));
    while (x < nTo - 1e-9)
    {
        const double nDiagonal = std::min(nHeight, nTo - x);
        y += ((bUp ? nTop : nBottom) - y) * (nDiagonal / nHeight);
        x += nDiagonal;
        aLine.append(basegfx::B2DPoint(x, y));
        if (x >= nTo - 1e-9)
            break;
        x += std::min(nPlateau, nTo - x);
        aLine.append(basegfx::B2DPoint(x, y));
        bUp = !bUp;
    }
    return aLine;
}

/** Replaces the '/' and 'X' glyph runs of VCL with diagonal strokes. */
void appendStrikeoutChars(basegfx::B2DPolyPolygon& rGeometry, double nFrom, double nTo, double nY,
                          const TextLineSpec& rSpec)
{
    if (rSpec.cell <= 0.0 || rSpec.height <= 0.0 || nTo <= nFrom)
        return;
    const double nHalf = rSpec.height / 2.0;
    for (double x = nFrom; x < nTo - 1e-9; x += rSpec.cell)
    {
        const double nRight = std::min(x + rSpec.cell, nTo);
        basegfx::B2DPolygon aSlash;
        aSlash.append(basegfx::B2DPoint(x, nY + nHalf));
        aSlash.append(basegfx::B2DPoint(nRight, nY - nHalf));
        rGeometry.append(aSlash);
        if (rSpec.crossed)
        {
            basegfx::B2DPolygon aCross;
            aCross.append(basegfx::B2DPoint(x, nY - nHalf));
            aCross.append(basegfx::B2DPoint(nRight, nY + nHalf));
            rGeometry.append(aCross);
        }
    }
}

basegfx::B2DPolygon accentMarkPolygon(double nSize)
{
    // Outline of FontEmphasisMark::Accent in a 1000 x 1000 box, as used by
    // vcl::font::EmphasisMark.
    struct Point
    {
        double x;
        double y;
        bool control;
    };
    static constexpr Point aPoints[] = {
        { 78, 0, false },    { 348, 79, true },   { 599, 235, true },  { 843, 469, false },
        { 938, 574, true },  { 990, 669, true },  { 990, 773, false }, { 990, 843, true },
        { 964, 895, true },  { 921, 947, false }, { 886, 982, true },  { 860, 999, true },
        { 825, 999, false }, { 764, 999, true },  { 721, 964, true },  { 686, 895, false },
        { 625, 791, true },  { 556, 660, true },  { 469, 504, false }, { 400, 400, true },
        { 261, 252, false }, { 61, 61, true },    { 0, 27, true },     { 9, 0, false }
    };
    const double nScale = nSize / 1000.0;
    basegfx::B2DPolygon aPolygon;
    std::vector<basegfx::B2DPoint> aPending;
    for (const auto& rPoint : aPoints)
    {
        if (rPoint.control)
        {
            aPending.emplace_back(rPoint.x * nScale, rPoint.y * nScale);
            continue;
        }
        aPolygon.append(basegfx::B2DPoint(rPoint.x * nScale, rPoint.y * nScale));
        const sal_uInt32 nIndex = aPolygon.count() - 1;
        if (nIndex && aPending.size() == 1)
        {
            // A single control point between two base points is a quadratic
            // segment; basegfx only knows cubic control points.
            aPolygon.setNextControlPoint(nIndex - 1, aPending[0]);
            aPolygon.setPrevControlPoint(nIndex, aPending[0]);
        }
        else if (nIndex && aPending.size() >= 2)
        {
            aPolygon.setNextControlPoint(nIndex - 1, aPending[0]);
            aPolygon.setPrevControlPoint(nIndex, aPending[1]);
        }
        aPending.clear();
    }
    aPolygon.setClosed(true);
    return aPolygon;
}

/** Shape of one emphasis mark, in a box of nSize x nSize at the origin. */
basegfx::B2DPolyPolygon emphasisMarkShape(FontEmphasisMark eStyle, double nSize)
{
    basegfx::B2DPolyPolygon aShape;
    const double nRadius = std::max(nSize / 2.0, constTextLinePixelMM / 2.0);
    const basegfx::B2DPoint aCenter(nRadius, nRadius);
    switch (eStyle)
    {
        case FontEmphasisMark::Accent:
            aShape.append(accentMarkPolygon(nSize));
            break;
        case FontEmphasisMark::Circle:
        {
            aShape.append(basegfx::utils::createPolygonFromEllipse(aCenter, nRadius, nRadius));
            const double nBorder = std::max(0.15 * nSize, constTextLinePixelMM);
            if (nRadius > nBorder)
                aShape.append(basegfx::utils::createPolygonFromEllipse(
                    aCenter, nRadius - nBorder, nRadius - nBorder));
            break;
        }
        case FontEmphasisMark::Dot:
        case FontEmphasisMark::Disc:
        default:
            aShape.append(basegfx::utils::createPolygonFromEllipse(aCenter, nRadius, nRadius));
            break;
    }
    return aShape;
}

/** page = Boundary.topLeft + CTM * local */
basegfx::B2DHomMatrix localToPage(const Placement& rPlacement)
{
    const auto& rCtm = rPlacement.ctm;
    basegfx::B2DHomMatrix aMatrix;
    aMatrix.set(0, 0, rCtm[0]);
    aMatrix.set(1, 0, rCtm[1]);
    aMatrix.set(0, 1, rCtm[2]);
    aMatrix.set(1, 1, rCtm[3]);
    aMatrix.set(0, 2, rPlacement.x);
    aMatrix.set(1, 2, rPlacement.y);
    return aMatrix;
}

struct MapperState
{
    MapMode mapMode;
    ::Color lineColor = COL_TRANSPARENT;
    ::Color fillColor = COL_TRANSPARENT;
    ::Color textColor = COL_BLACK;
    /// Colour of the underline (TEXTLINECOLOR); transparent means the text
    /// colour, the same rule OutputDevice::ImplDrawTextLine() applies.
    ::Color textLineColor = COL_TRANSPARENT;
    /// Colour of the overline (OVERLINECOLOR); transparent means the text
    /// colour.
    ::Color overlineColor = COL_TRANSPARENT;
    /// Background fill of the text (TEXTFILLCOLOR); transparent means none.
    ::Color textFillColor = COL_TRANSPARENT;
    vcl::Font font;
    /// Layout mode of the recording (MetaLayoutModeAction), which tells an
    /// RTL run from a left to right one.
    vcl::text::ComplexTextLayoutFlags layoutMode = vcl::text::ComplexTextLayoutFlags::Default;
    double alpha = 1.0;
    /// Clip areas in page millimetres; every entry further restricts the area.
    std::vector<basegfx::B2DPolyPolygon> clip;
    /// Page millimetres of the origin of the device a float transparency group is
    /// replayed on, unset outside of a group.  VCL draws the content of a group
    /// into a buffer that starts at the top left corner of the target rectangle,
    /// so an absolute map mode recorded inside the group is relative to that
    /// corner and not to the origin of the page.
    std::optional<basegfx::B2DPoint> groupOrigin;
};

struct Statistics
{
    std::map<int, sal_Int32> actions;
    std::map<OUString, sal_Int32> degraded;
};

/// Transparency of one mask stop.  VCL paints the mask as a greyscale gradient
/// and turns its luminance into the opacity, so the luminance of a stop scaled
/// by its intensity is the transparency: 0 is opaque, 255 fully transparent.
sal_uInt8 maskTransparency(const ::Color& rColor, sal_uInt16 nIntensity)
{
    return sal_uInt8(std::lround(double(rColor.GetLuminance()) * nIntensity / 100.0));
}

/** Millimetres that one logical unit of a map mode unit covers.  Returns false
    for units that have no size of their own: page pixels depend on the device
    resolution, a relative unit is defined by the map mode it is applied to and
    the system fonts depend on the system. */
bool mapUnitToMM(MapUnit eUnit, double& rMMPerUnit)
{
    switch (eUnit)
    {
        case MapUnit::MapPixel:
        case MapUnit::MapRelative:
        case MapUnit::MapSysFont:
        case MapUnit::MapAppFont:
            return false;
        default:
            break;
    }
    const auto [nMul, nDiv]
        = o3tl::getConversionMulDiv(MapToO3tlLength(eUnit), o3tl::Length::mm100);
    if (nMul == 0 || nDiv == 0)
        return false;
    rMMPerUnit = double(nMul) / double(nDiv) * constMMPerLogical;
    return rMMPerUnit > 0.0;
}

/** Map mode that replays the content metafile of a float transparency group in
    page coordinates.

    GDIMetaFile::Play(rOut, rPos, rSize) - the way VCL plays the content of a
    MetaFloatTransparentAction - maps the preferred origin of the metafile onto
    the target origin and its preferred size onto the target size; the preferred
    scale is not part of that mapping, because the preferred size is scaled as a
    whole.  Expressing the same mapping as a map mode keeps every recorded
    drawing operation of the group in its own coordinate system, including font
    sizes, line widths and the clip areas of the group.

    Returns false when the mapping is not available, for example for a metafile
    that only has a pixel based preferred size. */
bool groupMapMode(const GDIMetaFile& rMetaFile, const tools::Rectangle& rTarget,
                  const MapMode& rPageMode, MapMode& rResult)
{
    const MapMode aPrefMapMode(rMetaFile.GetPrefMapMode());
    const MapUnit eUnit = aPrefMapMode.GetMapUnit();
    double nMMPerUnit = 0.0;
    if (!mapUnitToMM(eUnit, nMMPerUnit))
        return false;

    const Size aPrefSize = rMetaFile.GetPrefSize();
    if (aPrefSize.Width() <= 0 || aPrefSize.Height() <= 0)
        return false;

    const basegfx::B2DRange aTarget = toMM(rTarget, rPageMode);
    if (!isUsable(aTarget) || aTarget.getWidth() <= 0.0 || aTarget.getHeight() <= 0.0)
        return false;

    // Millimetres that one logical unit of the group covers once its preferred
    // size is scaled onto the target rectangle.  The preferred scale of the
    // metafile is deliberately not used, see above.
    const double nGroupMMPerUnitX = aTarget.getWidth() / aPrefSize.Width();
    const double nGroupMMPerUnitY = aTarget.getHeight() / aPrefSize.Height();

    // The origin of a map mode is expressed in its own logical units, so the
    // target origin is converted back and the preferred origin removed.  It is
    // an integer, which keeps the position within half a logical unit of the
    // group (0.01 mm for the usual 1/100 mm coordinates).
    const Point aPrefOrigin = aPrefMapMode.GetOrigin();
    const double nOriginX = aTarget.getMinX() / nGroupMMPerUnitX - aPrefOrigin.X();
    const double nOriginY = aTarget.getMinY() / nGroupMMPerUnitY - aPrefOrigin.Y();

    rResult = MapMode(eUnit,
                      Point(tools::Long(std::lround(nOriginX)),
                            tools::Long(std::lround(nOriginY))),
                      Fraction(nGroupMMPerUnitX / nMMPerUnit),
                      Fraction(nGroupMMPerUnitY / nMMPerUnit));
    return true;
}

/// True when two objects of a transparency group cover each other, so that
/// blending them one by one would differ from blending the group.
bool anyOverlap(const std::vector<basegfx::B2DRange>& rRanges)
{
    for (size_t i = 0; i < rRanges.size(); ++i)
    {
        if (!isUsable(rRanges[i]) || rRanges[i].isEmpty())
            continue;
        for (size_t j = i + 1; j < rRanges.size(); ++j)
        {
            if (!isUsable(rRanges[j]) || rRanges[j].isEmpty())
                continue;
            if (rRanges[i].overlapsMore(rRanges[j]))
                return true;
        }
    }
    return false;
}
}

struct MetaFileMapper::Impl
{
    Package& package;
    sal_Int32 pageIndex;
    double pageWidth;
    double pageHeight;
    /// Resolution of the device the page was recorded on, 0 when it is not
    /// known (a plain metafile replay).
    tools::Long recordedDPIX = 0;
    tools::Long recordedDPIY = 0;
    /// Device with the resolution of the recording device, used for the
    /// decoration metrics in whole device pixels (see PixelMetrics).
    ScopedVclPtr<VirtualDevice> metricsDevice;
    /// Grapheme cell segmentation of the text runs, shared by every run of the
    /// page (see distributeLigatureAdvances()).
    css::uno::Reference<css::i18n::XBreakIterator> breakIterator;
    sal_Int32 mapped = 0;
    sal_Int32 skipped = 0;
    std::vector<MapperState> stateStack;
    Statistics statistics;
    /// Set while the objects of a transparency group are only counted and their
    /// ranges collected, so that the group can be mapped as one composite.
    bool dryRun = false;
    std::vector<basegfx::B2DRange> objectRanges;
    /// Set when the map mode of a probed group cannot be resolved, so that the
    /// group is replayed as a whole instead of mapping its objects.
    bool groupUnmappable = false;
    /// Set when a polygon gradient was handled completely, so that the caller
    /// drops the rest of its XGRAD sequence (see processActions()).
    bool consumedXgradSequence = false;
    /// Set after the first attempt to create the break iterator.
    bool breakIteratorTried = false;

    Impl(Package& rPackage, sal_Int32 nPageIndex, double nWidth, double nHeight,
         sal_Int32 nDPIX, sal_Int32 nDPIY)
        : package(rPackage)
        , pageIndex(nPageIndex)
        , pageWidth(nWidth)
        , pageHeight(nHeight)
        , recordedDPIX(nDPIX > 0 ? nDPIX : 0)
        , recordedDPIY(nDPIY > 0 ? nDPIY : 0)
    {
    }

    /** Grapheme cell segmentation of the text runs, created on first use.  A
        process without a component context (a plain metafile replay) has none
        and falls back to one cluster per character. */
    const css::uno::Reference<css::i18n::XBreakIterator>& getBreakIterator()
    {
        if (!breakIterator.is() && !breakIteratorTried)
        {
            breakIteratorTried = true;
            try
            {
                breakIterator = vcl::unohelper::CreateBreakIterator();
            }
            catch (...)
            {
                breakIterator.clear();
            }
        }
        return breakIterator;
    }

    void degrade(const OUString& rKind, const OUString& rDetail)
    {
        // Report every degradation once per page and kind to keep the report
        // readable for documents with many similar objects.
        auto& rCount = statistics.degraded[rKind];
        if (rCount++ == 0)
            package.addWarning(pageIndex, rKind, rDetail);
    }

    basegfx::B2DRange pageRange() const { return basegfx::B2DRange(0.0, 0.0, pageWidth, pageHeight); }

    basegfx::B2DRange clipRange(const MapperState& rState) const
    {
        basegfx::B2DRange aRange = pageRange();
        for (const auto& rClip : rState.clip)
        {
            if (!rClip.count())
                continue;
            const basegfx::B2DRange aClipRange = rClip.getB2DRange();
            if (!isUsable(aClipRange))
                continue;
            aRange.intersect(aClipRange);
        }
        return aRange;
    }

    /// Page-space clip areas expressed in the local coordinates of an object.
    std::vector<ClipPath> localClips(const MapperState& rState, const Placement& rPlacement) const
    {
        if (rState.clip.empty())
            return {};
        const basegfx::B2DRange aObjectRange(rPlacement.x, rPlacement.y,
                                            rPlacement.x + rPlacement.width,
                                            rPlacement.y + rPlacement.height);
        basegfx::B2DHomMatrix aPageToLocal(localToPage(rPlacement));
        if (!aPageToLocal.invert())
            return {};
        std::vector<ClipPath> aClips;
        for (const auto& rClip : rState.clip)
        {
            if (!rClip.count())
                continue;
            const basegfx::B2DRange aPageRange = rClip.getB2DRange();
            // A clip that already covers the object adds nothing.
            if (!isUsable(aPageRange) || aPageRange.isInside(aObjectRange))
                continue;
            basegfx::B2DPolyPolygon aLocal(rClip);
            aLocal.transform(aPageToLocal);
            const basegfx::B2DRange aRange = aLocal.getB2DRange();
            if (!isUsable(aRange) || aRange.isEmpty())
                continue;
            ClipPath aClip;
            aClip.commands = toCommands(aLocal);
            if (!aClip.commands.empty())
                aClips.push_back(std::move(aClip));
        }
        return aClips;
    }

    static std::vector<sal_uInt8> toPng(const Bitmap& rBitmap)
    {
        if (rBitmap.IsEmpty())
            return {};
        SvMemoryStream aStream;
        vcl::PngImageWriter aWriter(aStream);
        if (!aWriter.write(Graphic(rBitmap)))
            return {};
        const sal_uInt8* pData = static_cast<const sal_uInt8*>(aStream.GetData());
        return std::vector<sal_uInt8>(pData, pData + aStream.Tell());
    }

    /** In a dry run the object is not emitted, only its visible page range is
        recorded.  Returns true when the caller must not emit the object. */
    bool collectOnly(basegfx::B2DRange aRange, const MapperState& rState)
    {
        if (!dryRun)
            return false;
        // Only the part of an object that its clip leaves visible can overlap
        // another object of the transparency group.  Without the clip a
        // gradient that extends far outside its clip would still be treated as
        // overlapping a sibling that it no longer covers, and the whole group
        // would be rasterised for nothing.
        const basegfx::B2DRange aClip = clipRange(rState);
        if (isUsable(aClip) && !aClip.isEmpty())
            aRange.intersect(aClip);
        objectRanges.push_back(aRange);
        ++mapped;
        return true;
    }

    /** Replays recorded drawing operations into an image with the real alpha of
        the rendering.  Only used for operations OFD cannot express as vector
        objects; the replay goes through the same output device code as VCL, so
        gradients, masks and group transparency keep their real appearance. */
    void rasterizeInto(basegfx::B2DRange aTarget, const MapperState& rState,
                       std::u16string_view rKind,
                       const std::function<void(OutputDevice&)>& rReplay)
    {
        const basegfx::B2DRange aClip = clipRange(rState);
        if (isUsable(aClip) && !aClip.isEmpty())
            aTarget.intersect(aClip);
        if (!isUsable(aTarget) || aTarget.isEmpty() || aTarget.getWidth() < 0.02
            || aTarget.getHeight() < 0.02)
        {
            degrade(OUString(rKind), u"the affected area is empty"_ustr);
            return;
        }
        if (collectOnly(aTarget, rState))
            return;

        // Keep a single fallback bounded, so that an unexpected effect cannot
        // turn a whole page into a large bitmap.
        constexpr double constMaxPixels = 2048.0 * 2048.0;
        double nPixelsPerMM = constRasterDPI / 25.4;
        double nWidth = aTarget.getWidth() * nPixelsPerMM;
        double nHeight = aTarget.getHeight() * nPixelsPerMM;
        if (nWidth * nHeight > constMaxPixels)
        {
            const double nFactor = std::sqrt(constMaxPixels / (nWidth * nHeight));
            nPixelsPerMM *= nFactor;
            nWidth *= nFactor;
            nHeight *= nFactor;
        }
        const sal_Int32 nPixelsX = std::max<sal_Int32>(1, std::lround(nWidth));
        const sal_Int32 nPixelsY = std::max<sal_Int32>(1, std::lround(nHeight));
        const sal_Int32 nDPI = std::max<sal_Int32>(1, std::lround(nPixelsPerMM * 25.4));

        ScopedVclPtrInstance<VirtualDevice> aDevice(DeviceFormat::WITH_ALPHA);
        aDevice->SetOutputSizePixel(Size(nPixelsX, nPixelsY));
        // One millimetre of the page must cover nPixelsPerMM pixels.  The map
        // mode of the recording already describes the logical units, so only the
        // difference to the device resolution is applied, and the target
        // rectangle becomes the origin of the image.  The origin of the map
        // mode has to be taken into account as well: a chart records its
        // contents relative to the top left corner of the chart, and dropping
        // that offset would move every replayed operation by the position of
        // the chart on the page.
        const MapMode aRecorded(rState.mapMode);
        const Point aOrigin = OutputDevice::LogicToLogic(
            Point(tools::Long(std::lround(aTarget.getMinX() * 100.0)),
                  tools::Long(std::lround(aTarget.getMinY() * 100.0))),
            MapMode(MapUnit::Map100thMM), aRecorded);
        const Fraction aDpiFactor(nDPI, aDevice->GetDPIX());
        aDevice->SetMapMode(MapMode(aRecorded.GetMapUnit(), Point(-aOrigin.X(), -aOrigin.Y()),
                                   aRecorded.GetScaleX() * aDpiFactor,
                                   aRecorded.GetScaleY() * aDpiFactor));
        aDevice->SetBackground(Wallpaper(COL_TRANSPARENT));
        aDevice->Erase();
        {
            // The push/pop keeps the colours and the clip of the device out of
            // the image.
            auto popIt = aDevice->ScopedPush();
            rReplay(*aDevice);
        }

        // Read the result in device pixels: the replay map mode is not the
        // pixel coordinate system of the device.
        aDevice->SetMapMode(MapMode(MapUnit::MapPixel));
        const Bitmap aBitmap = aDevice->GetBitmap(Point(0, 0), Size(nPixelsX, nPixelsY));
        ImageObject aObject;
        aObject.data = toPng(aBitmap);
        if (aObject.data.empty())
        {
            degrade(OUString(rKind), u"rasterisation produced no image"_ustr);
            return;
        }
        aObject.placement.set(aTarget.getMinX(), aTarget.getMinY(), aTarget.getMaxX(),
                              aTarget.getMaxY());
        aObject.placement.ctm = { aObject.placement.width, 0.0, 0.0, aObject.placement.height, 0.0,
                                  0.0 };
        aObject.extension = u"png"_ustr;
        aObject.alpha = rState.alpha;
        aObject.clips = localClips(rState, aObject.placement);
        package.addImage(aObject);
        ++mapped;
    }

    /** Fallback for one recorded operation OFD cannot express. */
    void rasterizeAction(const MetaAction& rAction, const basegfx::B2DRange& rTarget,
                         const MapperState& rState, std::u16string_view rKind)
    {
        rasterizeInto(rTarget, rState, rKind, [&rAction](OutputDevice& rDevice) {
            // A replay of the recorded action applies the outer mask, the
            // position and the size of the operation.
            const_cast<MetaAction&>(rAction).Execute(&rDevice);
        });
    }

    /** Rasterises a recorded sub-metafile into an image object. */
    void rasterize(const GDIMetaFile& rMetaFile, const basegfx::B2DRange& rTarget,
                   const MapperState& rState, std::u16string_view rKind)
    {
        rasterizeInto(rTarget, rState, rKind, [&rMetaFile](OutputDevice& rDevice) {
            for (size_t i = 0; i < rMetaFile.GetActionSize(); ++i)
            {
                MetaAction* pAction = rMetaFile.GetAction(i);
                if (pAction)
                    pAction->Execute(&rDevice);
            }
        });
    }

    /** Fallback for a gradient OFD cannot express as a shading.

        The rasterised area is the geometry of the action (intersected with the
        clip by rasterizeInto()), not the clip itself: a chart records its wall
        gradient with the clip of the whole chart area, which would otherwise
        produce a huge image that covers the title, the axes and the legend. */
    void rasterizeGradient(const MetaAction& rAction, const MapperState& rState)
    {
        const basegfx::B2DRange aRange
            = actionTargetRange(rAction, rState.mapMode, recordedDPIX, recordedDPIY);
        if (!isUsable(aRange) || aRange.isEmpty())
        {
            degrade(u"gradient-fill"_ustr, u"the gradient has no target area"_ustr);
            return;
        }
        GDIMetaFile aSub;
        aSub.AddAction(rAction.Clone());
        aSub.SetPrefMapMode(rState.mapMode);
        rasterize(aSub, aRange, rState, u"gradient-fill"_ustr);
    }

    void addPath(const basegfx::B2DPolyPolygon& rGeometry, const MapperState& rState, bool bFill,
                 bool bStroke, double nLineWidth, const std::vector<double>& rDashes = {},
                 LineCap eCap = LineCap::Butt, LineJoin eJoin = LineJoin::Miter,
                 bool bEvenOdd = false, const Gradient* pFillGradient = nullptr)
    {
        if (!rGeometry.count())
            return;
        if (pFillGradient)
        {
            // A shading is a fill of its own geometry, independent of the fill
            // colour that happens to be current in the recording.
            bFill = true;
            bStroke = false;
        }
        if (bFill && !pFillGradient && rState.fillColor == COL_TRANSPARENT)
            bFill = false;
        if (bStroke && rState.lineColor == COL_TRANSPARENT)
            bStroke = false;
        if (!bFill && !bStroke)
        {
            ++skipped;
            return;
        }
        basegfx::B2DRange aRange = rGeometry.getB2DRange();
        if (!isUsable(aRange) || aRange.isEmpty())
            return;
        if (bStroke)
            aRange.grow(std::max(0.0, nLineWidth) / 2.0 + 0.05);

        if (collectOnly(aRange, rState))
            return;

        PathObject aObject;
        aObject.placement.set(aRange.getMinX(), aRange.getMinY(), aRange.getMaxX(),
                              aRange.getMaxY());
        basegfx::B2DPolyPolygon aLocal(rGeometry);
        aLocal.transform(basegfx::utils::createTranslateB2DHomMatrix(-aObject.placement.x,
                                                                    -aObject.placement.y));
        aObject.commands = toCommands(aLocal);
        if (aObject.commands.empty())
            return;
        aObject.fill = bFill;
        aObject.stroke = bStroke;
        aObject.evenOdd = bFill && bEvenOdd;
        aObject.fillColor = toColor(rState.fillColor);
        aObject.strokeColor = toColor(rState.lineColor);
        aObject.lineWidth = bStroke ? nLineWidth : 0.0;
        aObject.cap = eCap;
        aObject.join = eJoin;
        aObject.dashes = rDashes;
        if (pFillGradient)
        {
            // The shading is part of the object, so its coordinates are local
            // to the object like the geometry.
            aObject.fillGradient = std::make_unique<Gradient>(*pFillGradient);
            aObject.fillGradient->startX -= aObject.placement.x;
            aObject.fillGradient->startY -= aObject.placement.y;
            aObject.fillGradient->endX -= aObject.placement.x;
            aObject.fillGradient->endY -= aObject.placement.y;
        }
        aObject.alpha = rState.alpha;
        aObject.clips = localClips(rState, aObject.placement);
        package.addPath(aObject);
        ++mapped;
    }

    /** Maps a rectangular VCL gradient to a path filled with an OFD shading.

        The geometry is the rectangle of the action, and the clip only limits
        the painted area.  Returns false when the gradient has no shading
        counterpart, so that the caller replays it into an image instead. */
    bool addGradientRect(const MetaGradientAction& rAction, const MapperState& rState)
    {
        const basegfx::B2DRange aRange = toMM(rAction.GetRect(), rState.mapMode);
        if (!isUsable(aRange) || aRange.isEmpty())
        {
            degrade(u"gradient-fill"_ustr, u"the gradient has no target area"_ustr);
            return true;
        }
        Gradient aGradient;
        if (!toGradient(rAction.GetGradient(), rAction.GetRect(), rState.mapMode, aGradient))
            return false;
        basegfx::B2DRange aVisible(aRange);
        const basegfx::B2DRange aClip = clipRange(rState);
        if (isUsable(aClip) && !aClip.isEmpty())
            aVisible.intersect(aClip);
        if (!isUsable(aVisible) || aVisible.isEmpty())
        {
            degrade(u"gradient-fill"_ustr, u"the gradient is outside of the clip"_ustr);
            return true;
        }
        basegfx::B2DPolyPolygon aGeometry;
        aGeometry.append(basegfx::utils::createPolygonFromRect(aRange));
        addPath(aGeometry, rState, true, false, 0.0, {}, LineCap::Butt, LineJoin::Miter, false,
                &aGradient);
        return true;
    }

    /// What became of the gradient of a recorded poly-polygon.
    enum class PolygonGradient
    {
        /// The polygon became a path filled with a shading.
        Mapped,
        /// OFD has no shading for this gradient: replay the action into an image.
        Rasterise,
        /// The action paints nothing: no geometry, or nothing inside the clip.
        Empty
    };

    /** Maps a gradient of a recorded poly-polygon to a path filled with an OFD
        shading.

        VCL records such a gradient as an XGRAD sequence: the GRADIENTEX action
        carries the polygon, and the shading behind it is painted on the
        bounding box of that polygon and clipped to the polygon
        (OutputDevice::ClipAndDrawGradientMetafile()).  The geometry of the
        object is therefore the polygon, while the shading axis comes from its
        bounding box, which is the rectangle toGradient() expects.

        Only the clip of the recording is visible here: the polygon clip of the
        repeated shading is recorded behind the action (Push, ClipRegion,
        GRADIENT, Pop) and processActions() drops it with the rest of the XGRAD
        sequence.  The clip of the recording is a real clip, so it limits the
        visible area of the object like it does for every other object. */
    PolygonGradient addGradientPoly(const MetaGradientExAction& rAction,
                                    const MapperState& rState)
    {
        const tools::PolyPolygon& rPolyPoly(rAction.GetPolyPolygon());
        const tools::Rectangle aBoundRect(rPolyPoly.GetBoundRect());
        if (aBoundRect.IsEmpty())
        {
            degrade(u"gradient-fill"_ustr, u"the gradient polygon has no area"_ustr);
            return PolygonGradient::Empty;
        }

        const basegfx::B2DPolyPolygon aGeometry = toMM(rPolyPoly, rState.mapMode);
        const basegfx::B2DRange aRange = aGeometry.getB2DRange();
        if (!aGeometry.count() || !isUsable(aRange) || aRange.isEmpty())
        {
            degrade(u"gradient-fill"_ustr, u"the gradient polygon has no usable geometry"_ustr);
            return PolygonGradient::Empty;
        }

        // The clip of the recording limits what of the polygon is visible; a
        // polygon it excludes completely paints nothing.  A mask that hides an
        // object is not a degradation, so nothing is reported.
        basegfx::B2DRange aVisible(aRange);
        const basegfx::B2DRange aClip = clipRange(rState);
        if (isUsable(aClip) && !aClip.isEmpty())
            aVisible.intersect(aClip);
        if (!isUsable(aVisible) || aVisible.isEmpty())
        {
            ++skipped;
            return PolygonGradient::Empty;
        }

        Gradient aGradient;
        if (!toGradient(rAction.GetGradient(), aBoundRect, rState.mapMode, aGradient))
            return PolygonGradient::Rasterise;

        // A polygon gradient is painted through the region of its poly-polygon,
        // which fills even-odd: a sub-path inside another one punches a hole.
        // VCL fills the polygon whether or not its last point repeats the first
        // one, so every sub-path is closed explicitly instead of relying on the
        // reading application to close it.
        basegfx::B2DPolyPolygon aClosed(aGeometry);
        aClosed.setClosed(true);
        // The geometry and the shading stay the polygon; addPath() writes the
        // clip of the recording as Clips of the object, so a reader cuts the
        // visible part and a reader without Clips still shows the polygon.
        addPath(aClosed, rState, true, false, 0.0, {}, LineCap::Butt, LineJoin::Miter, true,
                &aGradient);
        return PolygonGradient::Mapped;
    }

    void addImage(Bitmap aBitmap, const basegfx::B2DRange& rTarget, const MapperState& rState,
                  bool bFlipX = false, bool bFlipY = false)
    {
        if (aBitmap.IsEmpty() || !isUsable(rTarget) || rTarget.isEmpty())
            return;
        basegfx::B2DRange aTarget = rTarget;
        const basegfx::B2DRange aClip = clipRange(rState);
        const bool bClipped = isUsable(aClip) && !aClip.isEmpty() && !aClip.isInside(aTarget);
        if (bClipped)
        {
            basegfx::B2DRange aVisible(rTarget);
            aVisible.intersect(aClip);
            if (!isUsable(aVisible) || aVisible.isEmpty())
            {
                ++skipped;
                return;
            }
            aTarget = aVisible;
        }
        if (aTarget.getWidth() < 0.02 || aTarget.getHeight() < 0.02)
        {
            ++skipped;
            return;
        }

        // VCL records a mirrored bitmap as a negative destination size (see
        // AdjustTwoRect()).  OFD has no negative CTM here, so crop the source
        // to the part that stays visible and mirror the pixels instead.  A
        // clipped image must crop the source range through the same flip,
        // otherwise a mirrored image shows the wrong half of its content.
        if (bClipped || bFlipX || bFlipY)
        {
            const Size aSize = aBitmap.GetSizePixel();
            if (aSize.Width() > 1 && aSize.Height() > 1 && rTarget.getWidth() > 0.0
                && rTarget.getHeight() > 0.0)
            {
                double nLeft = (aTarget.getMinX() - rTarget.getMinX()) / rTarget.getWidth();
                double nRight = (aTarget.getMaxX() - rTarget.getMinX()) / rTarget.getWidth();
                double nTop = (aTarget.getMinY() - rTarget.getMinY()) / rTarget.getHeight();
                double nBottom = (aTarget.getMaxY() - rTarget.getMinY()) / rTarget.getHeight();
                if (bFlipX)
                {
                    const double nOldLeft = nLeft;
                    nLeft = 1.0 - nRight;
                    nRight = 1.0 - nOldLeft;
                }
                if (bFlipY)
                {
                    const double nOldTop = nTop;
                    nTop = 1.0 - nBottom;
                    nBottom = 1.0 - nOldTop;
                }
                nLeft = std::clamp(nLeft, 0.0, 1.0);
                nRight = std::clamp(nRight, 0.0, 1.0);
                nTop = std::clamp(nTop, 0.0, 1.0);
                nBottom = std::clamp(nBottom, 0.0, 1.0);
                tools::Rectangle aSource(
                    Point(tools::Long(std::floor(nLeft * aSize.Width())),
                          tools::Long(std::floor(nTop * aSize.Height()))),
                    Size(tools::Long(std::ceil((nRight - nLeft) * aSize.Width())),
                         tools::Long(std::ceil((nBottom - nTop) * aSize.Height()))));
                aSource.Intersection(tools::Rectangle(Point(0, 0), aSize));
                if (!aSource.IsEmpty())
                    aBitmap.Crop(aSource);
                else
                {
                    ++skipped;
                    return;
                }
            }
        }
        if (bFlipX)
            aBitmap.Mirror(BmpMirrorFlags::Horizontal);
        if (bFlipY)
            aBitmap.Mirror(BmpMirrorFlags::Vertical);

        if (collectOnly(aTarget, rState))
            return;
        ImageObject aObject;
        aObject.placement.set(aTarget.getMinX(), aTarget.getMinY(), aTarget.getMaxX(),
                              aTarget.getMaxY());
        // Readers map an image resource onto the unit square given by the CTM.
        aObject.placement.ctm = { aObject.placement.width, 0.0, 0.0, aObject.placement.height, 0.0,
                                  0.0 };
        aObject.data = toPng(aBitmap);
        aObject.extension = u"png"_ustr;
        aObject.alpha = rState.alpha;
        if (aObject.data.empty())
        {
            degrade(u"image"_ustr, u"PNG encoding failed"_ustr);
            return;
        }
        aObject.clips = localClips(rState, aObject.placement);
        package.addImage(aObject);
        ++mapped;
    }

    void addImageAt(const Bitmap& rBitmap, const Point& rPoint, const MapperState& rState)
    {
        const basegfx::B2DPoint aTopLeft = toMM(rPoint, rState.mapMode);
        const Size aSize = rBitmap.GetSizePixel();
        addImage(Bitmap(rBitmap),
                 basegfx::B2DRange(aTopLeft.getX(), aTopLeft.getY(),
                                   aTopLeft.getX() + toMM(aSize.Width(), rState.mapMode, false),
                                   aTopLeft.getY() + toMM(aSize.Height(), rState.mapMode, true)),
                 rState);
    }

    /** Maps a BMPSCALEPART style action: a part of a bitmap drawn into a box.

        The source rectangle is in bitmap pixels and can reach beyond the
        bitmap.  VCL clips the source to the bitmap and shrinks the destination
        with it (AdjustTwoRect()), so the visible pixels keep their place
        instead of being stretched over the whole destination.  A negative
        destination width or height mirrors the part, see addImage().

        When the recording resolution is known the shrink follows
        AdjustTwoRect() in whole recording device pixels, including the
        inclusive (dest - 1) / (src - 1) factor.  Without it the historical
        proportional shrink is kept, because the pixel counts are unknown. */
    void addScalePart(Bitmap aBitmap, const Point& rSrcPoint, const Size& rSrcSize,
                      const Point& rDestPoint, const Size& rDestSize, const MapperState& rState)
    {
        if (aBitmap.IsEmpty() || rSrcSize.Width() <= 0 || rSrcSize.Height() <= 0)
            return;
        const Size aBitmapSize = aBitmap.GetSizePixel();
        const bool bFlipX = rDestSize.Width() < 0;
        const bool bFlipY = rDestSize.Height() < 0;
        basegfx::B2DRange aTarget = toMMBox(rDestPoint, rDestSize, rState.mapMode);

        double nPixelsX = 0.0;
        double nPixelsY = 0.0;
        if (pixelsPerUnit(rState.mapMode, recordedDPIX, false, nPixelsX)
            && pixelsPerUnit(rState.mapMode, recordedDPIY, true, nPixelsY))
        {
            const double nDestWidthPixels
                = std::abs(double(roundedLength(double(rDestSize.Width()) * nPixelsX)));
            const double nDestHeightPixels
                = std::abs(double(roundedLength(double(rDestSize.Height()) * nPixelsY)));
            const tools::Long nSrcX = bFlipX
                                          ? aBitmapSize.Width() - rSrcPoint.X()
                                                - rSrcSize.Width()
                                          : rSrcPoint.X();
            const tools::Long nSrcY = bFlipY
                                          ? aBitmapSize.Height() - rSrcPoint.Y()
                                                - rSrcSize.Height()
                                          : rSrcPoint.Y();
            // The same condition AdjustTwoRect() uses to start cropping.
            const bool bOutside = nSrcX < 0 || nSrcX >= aBitmapSize.Width() || nSrcY < 0
                                  || nSrcY >= aBitmapSize.Height()
                                  || nSrcX + rSrcSize.Width() > aBitmapSize.Width()
                                  || nSrcY + rSrcSize.Height() > aBitmapSize.Height();
            if (bOutside)
            {
                ScalePartCrop aCrop;
                if (!adjustScalePartCrop(aBitmapSize, rSrcPoint, rSrcSize, nDestWidthPixels,
                                         nDestHeightPixels, bFlipX, bFlipY, aCrop))
                {
                    ++skipped;
                    return;
                }
                const double nWidth = aTarget.getWidth();
                const double nHeight = aTarget.getHeight();
                aTarget = basegfx::B2DRange(aTarget.getMinX() + aCrop.startX * nWidth,
                                            aTarget.getMinY() + aCrop.startY * nHeight,
                                            aTarget.getMinX() + aCrop.endX * nWidth,
                                            aTarget.getMinY() + aCrop.endY * nHeight);
                aBitmap.Crop(aCrop.source);
                addImage(std::move(aBitmap), aTarget, rState, bFlipX, bFlipY);
                return;
            }
        }

        const tools::Long nLeft = std::max<tools::Long>(0, rSrcPoint.X());
        const tools::Long nTop = std::max<tools::Long>(0, rSrcPoint.Y());
        const tools::Long nRight = std::min(aBitmapSize.Width(), rSrcPoint.X() + rSrcSize.Width());
        const tools::Long nBottom
            = std::min(aBitmapSize.Height(), rSrcPoint.Y() + rSrcSize.Height());
        if (nRight <= nLeft || nBottom <= nTop)
        {
            ++skipped;
            return;
        }

        // The part of the source that the bitmap does not cover, as a fraction
        // of the recorded source rectangle.
        const double nCutLeft = double(nLeft - rSrcPoint.X()) / rSrcSize.Width();
        const double nCutTop = double(nTop - rSrcPoint.Y()) / rSrcSize.Height();
        const double nCutRight
            = double(rSrcPoint.X() + rSrcSize.Width() - nRight) / rSrcSize.Width();
        const double nCutBottom
            = double(rSrcPoint.Y() + rSrcSize.Height() - nBottom) / rSrcSize.Height();

        // A mirrored destination shows the source in reverse order, so the part
        // that is cut from the start of the source is cut from the end of the
        // destination box.
        const double nWidth = aTarget.getWidth();
        const double nHeight = aTarget.getHeight();
        const double nCutMinX = bFlipX ? nCutRight : nCutLeft;
        const double nCutMaxX = bFlipX ? nCutLeft : nCutRight;
        const double nCutMinY = bFlipY ? nCutBottom : nCutTop;
        const double nCutMaxY = bFlipY ? nCutTop : nCutBottom;
        aTarget = basegfx::B2DRange(aTarget.getMinX() + nCutMinX * nWidth,
                                    aTarget.getMinY() + nCutMinY * nHeight,
                                    aTarget.getMaxX() - nCutMaxX * nWidth,
                                    aTarget.getMaxY() - nCutMaxY * nHeight);

        aBitmap.Crop(tools::Rectangle(Point(nLeft, nTop), Size(nRight - nLeft, nBottom - nTop)));
        addImage(std::move(aBitmap), aTarget, rState, bFlipX, bFlipY);
    }

    /// Glyph outlines of a text run in page millimetres around the baseline.
    /// rAdvances optionally gives the advances of the run per UTF-16 unit; they
    /// place the glyphs the way the recording laid the run out instead of using
    /// the natural advances of the font.
    bool glyphOutlines(const OUString& rText, const basegfx::B2DPoint& rBaseline,
                       const MapperState& rState, basegfx::B2DPolyPolygon& rGeometry,
                       const std::vector<double>* pAdvances = nullptr) const;
    /// One entry per glyph of a run, in device units around the baseline origin.
    bool glyphOutlineGlyphs(const OUString& rText, const MapperState& rState,
                            const std::vector<double>* pAdvances,
                            std::vector<basegfx::B2DPolyPolygon>& rGlyphs) const;
    /// Shape of the glyph a font draws for a code point it does not have.
    bool replacementGlyph(const MapperState& rState, basegfx::B2DPolyPolygon& rShape) const;

    /** Font metrics of the state font, in millimetres. */
    bool fontMetrics(const MapperState& rState, FontMetric& rMetric, vcl::Font& rFontMM) const
    {
        ScopedVclPtrInstance<VirtualDevice> aDevice;
        aDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
        rFontMM = fontToMM(rState.font, rState.mapMode);
        aDevice->SetFont(rFontMM);
        rMetric = aDevice->GetFontMetric();
        return std::abs(rFontMM.GetFontSize().Height()) > 0;
    }

    /** Font metrics of a run in whole device pixels of the recording device.

        The device has the resolution of the recording device and maps one
        logical unit to one pixel, so FontMetric reports the integers VCL
        derives the decoration metrics from.  The font is selected from the
        same 1/100 mm size the recording device selected it with, so the pixel
        height - and with it the font instance - is the one of the recording.
        An invalid result means the caller did not know the resolution. */
    PixelMetrics decorationPixels(const vcl::Font& rFontMM)
    {
        PixelMetrics aPixels;
        if (recordedDPIX <= 0 || recordedDPIY <= 0)
            return aPixels;
        if (!metricsDevice)
        {
            metricsDevice = VclPtr<VirtualDevice>::Create(DeviceFormat::WITHOUT_ALPHA);
            metricsDevice->SetReferenceDevice(recordedDPIX, recordedDPIY);
        }
        metricsDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
        metricsDevice->SetFont(rFontMM);
        const Size aPixelSize = metricsDevice->LogicToPixel(rFontMM.GetFontSize());
        vcl::Font aPixelFont(rFontMM);
        aPixelFont.SetFontSize(aPixelSize);
        metricsDevice->SetMapMode(MapMode(MapUnit::MapPixel));
        metricsDevice->SetFont(aPixelFont);
        const FontMetric aMetric = metricsDevice->GetFontMetric();
        aPixels.ascent = std::abs(aMetric.GetAscent());
        aPixels.descent = std::abs(aMetric.GetDescent());
        aPixels.dpiX = recordedDPIX;
        aPixels.dpiY = recordedDPIY;
        return aPixels;
    }

    void addTextObject(const OUString& rText, const basegfx::B2DPoint& rBaseline,
                       const std::vector<double>& rAdvances, const MapperState& rState);
    /** Text object of a vertical run (tb-rl / tb-lr), written with the OFD
        vertical form: the run advances along DeltaY, ReadDirection is 90 and
        CharDirection keeps the upright glyphs upright.  Returns false when the
        run has nothing to place. */
    bool addVerticalTextObject(const OUString& rText,
                               const std::vector<OUString>& rCharacters,
                               const std::vector<double>& rAdvances,
                               const basegfx::B2DPoint& rBaseline, double nAscent, double nDescent,
                               double nSize, double nCharScale, const ::Color& rTextColor,
                               const vcl::Font& rFont, const MapperState& rState);
    void addGlyphOutlines(const OUString& rText, const basegfx::B2DPoint& rBaseline,
                          const MapperState& rState,
                          const std::vector<double>* pAdvances = nullptr);
    /** Filled glyph outlines of a run of private use symbol characters (the
        bullets of Writer and Impress, Wingdings/Webdings text).  rAdvances holds
        one advance per UTF-16 unit of the run.  Returns false when the recorded
        font has no real glyphs for the code points of the run; the caller then
        keeps the text object. */
    bool addSymbolOutlines(const OUString& rText, const std::vector<double>& rAdvances,
                           const basegfx::B2DPoint& rBaseline, const MapperState& rState);
    /** Underline, overline and strikeout of one run.  rSegments holds the ranges
        of the run that carry the lines (one range per word in the word line
        mode). */
    void addTextLines(const std::vector<std::pair<double, double>>& rSegments,
                      FontLineStyle eUnderline, FontLineStyle eOverline,
                      FontStrikeout eStrikeout, const TextLineMetrics& rMetrics,
                      const basegfx::B2DHomMatrix& rRotation, const basegfx::B2DPoint& rBaseline,
                      const MapperState& rState, bool bUnderlineAbove,
                      const PixelMetrics& rPixels = PixelMetrics());
    /** Emphasis marks of one run, as filled or ring shaped vector geometry.
        rCharacters holds the characters of the run (surrogate pairs merged)
        together with their advances, so that a logical character index never
        splits a surrogate pair. */
    void addEmphasisMarks(const std::vector<OUString>& rCharacters,
                          const std::vector<double>& rAdvances, const TextLineMetrics& rMetrics,
                          const vcl::Font& rFont, const PixelMetrics& rPixels,
                          const basegfx::B2DHomMatrix& rRotation, const basegfx::B2DPoint& rBaseline,
                          const MapperState& rState);
    /** Decorations recorded as their own MetaTextLineAction. */
    void addTextLineAction(const Point& rStart, double nWidth, FontStrikeout eStrikeout,
                           FontLineStyle eUnderline, FontLineStyle eOverline,
                           const MapperState& rState);
    bool applyMapMode(const MapMode& rRecorded, MapperState& rState);
    void processActions(const GDIMetaFile& rMetaFile, MapperState& rState, int nDepth);
    void processAction(const MetaAction& rAction, MapperState& rState, int nDepth);
};

/** Applies a map mode recorded in the metafile to the state of the replay.

    VCL executes MetaMapModeAction as OutputDevice::SetMapMode(), so a map mode
    of an absolute unit replaces the map mode the replay started with.  Inside a
    transparency group that start is the mapping of the group onto the page, but
    the device of the group keeps its own origin, so only the scaling of the
    group is lost - see the groupOrigin member.

    A MapUnit::MapRelative map mode is relative to the current one and keeps its
    unit: OutputDevice::SetMapMode() multiplies the scale of the current map mode
    by the relative scale and divides the origin of the current map mode by it
    before it adds the recorded origin.  The page position of everything drawn
    with the current map mode is therefore the base of the relative one, and the
    recorded coordinates become finer or coarser by its scale.

    Returns false when the map mode has no usable mapping. */
bool MetaFileMapper::Impl::applyMapMode(const MapMode& rRecorded, MapperState& rState)
{
    const MapUnit eUnit = rRecorded.GetMapUnit();
    if (eUnit != MapUnit::MapRelative)
    {
        if (!rState.groupOrigin)
        {
            rState.mapMode = rRecorded;
            return true;
        }
        double nMMPerUnit = 0.0;
        const double nScaleX = static_cast<double>(rRecorded.GetScaleX());
        const double nScaleY = static_cast<double>(rRecorded.GetScaleY());
        if (!mapUnitToMM(eUnit, nMMPerUnit) || nScaleX == 0.0 || nScaleY == 0.0)
            return false;
        // The recorded origin is relative to the origin of the device the group
        // is replayed on, which is the top left corner of its buffer in page
        // millimetres.  The origin of a map mode is expressed in its own logical
        // units, so the corner is converted back through the new mapping.
        const Point aRecorded(rRecorded.GetOrigin());
        rState.mapMode
            = MapMode(eUnit,
                      Point(tools::Long(std::lround(rState.groupOrigin->getX()
                                                    / (nMMPerUnit * nScaleX)
                                                    + aRecorded.X())),
                            tools::Long(std::lround(rState.groupOrigin->getY()
                                                    / (nMMPerUnit * nScaleY)
                                                    + aRecorded.Y()))),
                      rRecorded.GetScaleX(), rRecorded.GetScaleY());
        return true;
    }

    const Fraction aRelativeX(rRecorded.GetScaleX());
    const Fraction aRelativeY(rRecorded.GetScaleY());
    if (aRelativeX.GetNumerator() == 0 || aRelativeY.GetNumerator() == 0)
        return false;
    const MapMode aCurrent(rState.mapMode);
    if (aCurrent.GetMapUnit() == MapUnit::MapRelative)
        return false;
    const Point aOrigin(aCurrent.GetOrigin());
    const Point aRecorded(rRecorded.GetOrigin());
    // OutputDevice::SetMapMode() divides the offset of the current map mode by
    // the relative scale and adds the recorded origin (ImplCalcMapResolution,
    // funcCalcOffset).  The offsets are page coordinates in the logical unit of
    // the current map mode while the relative scale is a fine fraction: a chart
    // records 15623541/15625000 on top of an offset of 1905, and the product
    // 29765625000 leaves the 32 bit numerator of tools::Fraction.  The Fraction
    // arithmetic wrapped around, so the origin became small (421, -1 instead of
    // 2070, 9687) and put every chart label and grid line of a Calc chart at the
    // page origin.  The scaling is done in 64 bit integers here, with the same
    // rounding as VCL.
    const auto scaleOrigin = [](tools::Long nOffset, const Fraction& rScale) {
        const sal_Int64 nNumerator = rScale.GetNumerator();
        const sal_Int64 nDenominator = rScale.GetDenominator();
        if (nNumerator == 0)
            return sal_Int64(nOffset);
        sal_Int64 nValue = sal_Int64(nOffset) * nDenominator;
        if (nOffset >= 0)
            nValue += nNumerator >= 0 ? nNumerator / 2 : (nNumerator + 1) / 2;
        else
            nValue -= nNumerator >= 0 ? (nNumerator - 1) / 2 : nNumerator / 2;
        return nValue / nNumerator;
    };
    const auto addOrigin = [](sal_Int64 nOffset, tools::Long nRecorded) {
        constexpr sal_Int64 nMin = std::numeric_limits<sal_Int32>::min();
        constexpr sal_Int64 nMax = std::numeric_limits<sal_Int32>::max();
        return tools::Long(std::clamp(nOffset + nRecorded, nMin, nMax));
    };
    rState.mapMode = MapMode(
        aCurrent.GetMapUnit(),
        Point(addOrigin(scaleOrigin(aOrigin.X(), aRelativeX), aRecorded.X()),
              addOrigin(scaleOrigin(aOrigin.Y(), aRelativeY), aRecorded.Y())),
        Fraction::MakeFraction(aCurrent.GetScaleX().GetNumerator(),
                               aRelativeX.GetNumerator(),
                               aCurrent.GetScaleX().GetDenominator(),
                               aRelativeX.GetDenominator()),
        Fraction::MakeFraction(aCurrent.GetScaleY().GetNumerator(),
                               aRelativeY.GetNumerator(),
                               aCurrent.GetScaleY().GetDenominator(),
                               aRelativeY.GetDenominator()));
    return true;
}

bool MetaFileMapper::Impl::glyphOutlineGlyphs(
    const OUString& rText, const MapperState& rState, const std::vector<double>* pAdvances,
    std::vector<basegfx::B2DPolyPolygon>& rGlyphs) const
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
    vcl::Font aFont(fontToMM(rState.font, rState.mapMode));
    aFont.SetAlignment(ALIGN_BASELINE);
    aDevice->SetFont(aFont);
    // The device works in 1/100 mm, so the advances of the run (millimetres)
    // become the cumulative DX array the layout expects.  pAdvances holds one
    // advance per UTF-16 unit, like a DX array; a vector that does not describe
    // the whole run is ignored instead of placing the glyphs wrongly.
    KernArray aPositions;
    if (pAdvances && pAdvances->size() == size_t(rText.getLength()))
    {
        aPositions.resize(pAdvances->size());
        double nPosition = 0.0;
        for (size_t i = 0; i < pAdvances->size(); ++i)
        {
            nPosition += (*pAdvances)[i];
            aPositions[i] = std::round(nPosition / constMMPerLogical);
        }
    }
    return aDevice->GetTextOutlines(rGlyphs, rText, 0, 0, -1, 0, aPositions) && !rGlyphs.empty();
}

bool MetaFileMapper::Impl::replacementGlyph(const MapperState& rState,
                                            basegfx::B2DPolyPolygon& rShape) const
{
    // U+10FFFF is a noncharacter: no font maps it, so its outlines are the
    // replacement glyph of the face (a box or a blank), which has the same shape
    // for every missing code point of that face.
    std::vector<basegfx::B2DPolyPolygon> aGlyphs;
    if (!glyphOutlineGlyphs(u"\U0010FFFF"_ustr, rState, nullptr, aGlyphs)
        || aGlyphs.size() != 1)
        return false;
    rShape = std::move(aGlyphs.front());
    return rShape.count() > 0;
}

bool MetaFileMapper::Impl::glyphOutlines(const OUString& rText,
                                         const basegfx::B2DPoint& rBaseline,
                                         const MapperState& rState,
                                         basegfx::B2DPolyPolygon& rGeometry,
                                         const std::vector<double>* pAdvances) const
{
    std::vector<basegfx::B2DPolyPolygon> aGlyphs;
    if (!glyphOutlineGlyphs(rText, rState, pAdvances, aGlyphs))
        return false;
    for (const auto& rGlyph : aGlyphs)
        rGeometry.append(rGlyph);
    if (!rGeometry.count())
        return false;
    // Outlines are in device units (1/100 mm) around the baseline origin.
    basegfx::B2DHomMatrix aTransform;
    aTransform.set(0, 0, constMMPerLogical);
    aTransform.set(1, 1, constMMPerLogical);
    const double nOrientation = rState.font.GetOrientation().get() * 0.1 * M_PI / 180.0;
    if (std::abs(nOrientation) > 1e-9)
        rGeometry.transform(rotationMatrix(nOrientation));
    rGeometry.transform(aTransform);
    rGeometry.transform(
        basegfx::utils::createTranslateB2DHomMatrix(rBaseline.getX(), rBaseline.getY()));
    return true;
}

void MetaFileMapper::Impl::addGlyphOutlines(const OUString& rText,
                                            const basegfx::B2DPoint& rBaseline,
                                            const MapperState& rState,
                                            const std::vector<double>* pAdvances)
{
    basegfx::B2DPolyPolygon aGeometry;
    if (!glyphOutlines(rText, rBaseline, rState, aGeometry, pAdvances))
    {
        degrade(u"text-outline"_ustr, u"glyph outlines are not available"_ustr);
        return;
    }

    MapperState aOutline(rState);
    // Outlined text is stroke only; a reader must show the same glyph contours
    // and counters instead of substituting a different font.
    aOutline.fillColor = COL_TRANSPARENT;
    aOutline.lineColor = rState.textColor;
    const double nSize = std::abs(rState.font.GetFontSize().Height()) * constMMPerLogical;
    addPath(aGeometry, aOutline, false, true, std::max(0.03, nSize * 0.005));
}

bool MetaFileMapper::Impl::addSymbolOutlines(const OUString& rText,
                                             const std::vector<double>& rAdvances,
                                             const basegfx::B2DPoint& rBaseline,
                                             const MapperState& rState)
{
    std::vector<basegfx::B2DPolyPolygon> aGlyphs;
    if (!glyphOutlineGlyphs(rText, rState, &rAdvances, aGlyphs))
    {
        degrade(u"text-symbol"_ustr,
                u"the glyph outlines of a symbol font are not available"_ustr);
        return false;
    }

    // Code points of the private use area are only covered by the face that was
    // used to record them.  The OpenSymbol of current LibreOffice keeps its list
    // bullets at U+2022/U+25AA/U+25E6 and has no glyph at the private use code
    // points that older documents still carry, so it answers with its
    // replacement box.  Writing those boxes as vector geometry would freeze a
    // rendering error: the text object is kept instead, so a reader that has a
    // symbol face can still draw the character.
    basegfx::B2DPolyPolygon aReplacement;
    if (replacementGlyph(rState, aReplacement)
        && onlyReplacementGlyphs(aGlyphs, aReplacement))
    {
        degrade(u"text-symbol"_ustr,
                u"the font of the run has no glyph for its private use code points"_ustr);
        return false;
    }

    basegfx::B2DPolyPolygon aGeometry;
    for (const auto& rGlyph : aGlyphs)
        aGeometry.append(rGlyph);
    if (!aGeometry.count())
        return false;
    // Outlines are in device units (1/100 mm) around the baseline origin.
    basegfx::B2DHomMatrix aTransform;
    aTransform.set(0, 0, constMMPerLogical);
    aTransform.set(1, 1, constMMPerLogical);
    const double nOrientation = rState.font.GetOrientation().get() * 0.1 * M_PI / 180.0;
    if (std::abs(nOrientation) > 1e-9)
        aGeometry.transform(rotationMatrix(nOrientation));
    aGeometry.transform(aTransform);
    aGeometry.transform(
        basegfx::utils::createTranslateB2DHomMatrix(rBaseline.getX(), rBaseline.getY()));

    MapperState aFillState(rState);
    // A bullet is filled text, not an outline: fill the glyph contours with the
    // text colour and draw no stroke.  The counters of a glyph are their own
    // contours, which the non zero winding rule of the reader turns into holes.
    aFillState.fillColor = rState.textColor;
    aFillState.lineColor = COL_TRANSPARENT;
    addPath(aGeometry, aFillState, true, false, 0.0);
    return true;
}

void MetaFileMapper::Impl::addTextLines(const std::vector<std::pair<double, double>>& rSegments,
                                        FontLineStyle eUnderline, FontLineStyle eOverline,
                                        FontStrikeout eStrikeout,
                                        const TextLineMetrics& rMetrics,
                                        const basegfx::B2DHomMatrix& rRotation,
                                        const basegfx::B2DPoint& rBaseline,
                                        const MapperState& rState, bool bUnderlineAbove,
                                        const PixelMetrics& rPixels)
{
    if (rSegments.empty())
        return;
    // VCL falls back to the text colour when no explicit line colour is set
    // (OutputDevice::ImplDrawTextLine()).
    const ::Color aUnderlineColor
        = rState.textLineColor == COL_TRANSPARENT ? rState.textColor : rState.textLineColor;
    const ::Color aOverlineColor
        = rState.overlineColor == COL_TRANSPARENT ? rState.textColor : rState.overlineColor;

    const auto emit = [&](const TextLineSpec& rSpec, const ::Color& rColor) {
        if (rSpec.kind == TextLineSpec::Kind::None || rSpec.size <= 0.0
            || rColor == COL_TRANSPARENT)
            return;
        for (const double nOffset : rSpec.offsets)
        {
            basegfx::B2DPolyPolygon aLocal;
            for (const auto& [nFrom, nTo] : rSegments)
            {
                if (nTo <= nFrom)
                    continue;
                if (rSpec.kind == TextLineSpec::Kind::Wave)
                    aLocal.append(waveTextLine(nFrom, nTo, nOffset, rSpec.height,
                                               rPixels.valid() ? rPixels.pixelMMY()
                                                               : constTextLinePixelMM));
                else if (rSpec.kind == TextLineSpec::Kind::StrikeoutChar)
                    appendStrikeoutChars(aLocal, nFrom, nTo, nOffset, rSpec);
                else
                    aLocal.append(straightTextLine(nFrom, nTo, nOffset));
            }
            if (!aLocal.count())
                continue;
            // The geometry is built in text coordinates and mapped with the
            // rotation of the font, so rotated text keeps its decorations.
            basegfx::B2DHomMatrix aMatrix(rRotation);
            aMatrix.set(0, 2, rBaseline.getX());
            aMatrix.set(1, 2, rBaseline.getY());
            basegfx::B2DPolyPolygon aPage(aLocal);
            aPage.transform(aMatrix);

            MapperState aLine(rState);
            aLine.fillColor = COL_TRANSPARENT;
            aLine.lineColor = rColor;
            addPath(aPage, aLine, false, true, rSpec.size, rSpec.dashes);
        }
    };

    emit(textLineSpec(eUnderline, rMetrics, bUnderlineAbove, rPixels), aUnderlineColor);
    emit(textLineSpec(eOverline, rMetrics, true, rPixels), aOverlineColor);
    emit(strikeoutSpec(eStrikeout, rMetrics), rState.textColor);
}

void MetaFileMapper::Impl::addEmphasisMarks(const std::vector<OUString>& rCharacters,
                                            const std::vector<double>& rAdvances,
                                            const TextLineMetrics& rMetrics,
                                            const vcl::Font& rFont,
                                            const PixelMetrics& rPixels,
                                            const basegfx::B2DHomMatrix& rRotation,
                                            const basegfx::B2DPoint& rBaseline,
                                            const MapperState& rState)
{
    const FontEmphasisMark eMark = rFont.GetEmphasisMark();
    const FontEmphasisMark eStyle = eMark & FontEmphasisMark::Style;
    if (eStyle == FontEmphasisMark::NONE || rMetrics.emphasisHeight <= 0.0)
        return;
    // vcl::font::EmphasisMark sizes the mark from the emphasis area: 55 % of it
    // for a dot, 80 % for circle, disc and accent.
    const double nPixel = rPixels.valid() ? rPixels.pixelMMY() : constTextLinePixelMM;
    const double nHeight = std::max(rMetrics.emphasisHeight, 3.0 * nPixel);
    const double nSize = (eStyle == FontEmphasisMark::Dot ? 0.55 : 0.8) * nHeight;
    // `nOffY = 1 + DPIY / 300` whole device pixels is the visible pixel space of
    // vcl::font::EmphasisMark.  It is only added when the mark leaves it free
    // (nSpaceY = height - mark size >= 2 * nOffY), and the historical 1/300 inch
    // pixel assumes the two pixels of a 300 dpi device.
    const double nGapPixels = rPixels.valid() ? 1.0 + double(rPixels.dpiY / 300) : 2.0;
    const bool bBelow = bool(eMark & FontEmphasisMark::PosBelow);
    double nYOffset = eStyle == FontEmphasisMark::Dot ? 0.125 * nHeight : 0.0;
    if ((nHeight - nSize) / nPixel >= 2.0 * nGapPixels)
        nYOffset += nGapPixels * nPixel;
    // Above the text the mark is placed with its own height in front of the
    // ascent (vcl::font::EmphasisMark adds nDotSize for that direction only).
    if (!bBelow)
        nYOffset += nSize;
    const double nTop = bBelow ? rMetrics.descent + nYOffset : -(rMetrics.ascent + nYOffset);

    basegfx::B2DPolyPolygon aMarks;
    double nX = 0.0;
    const size_t nLength = std::min(rCharacters.size(), rAdvances.size());
    for (size_t i = 0; i < nLength; ++i)
    {
        const double nAdvance = rAdvances[i];
        const OUString& rCharacter = rCharacters[i];
        // A surrogate pair is one character and gets one mark, centred in the
        // advance of the pair; spaces and line breaks get none.
        const bool bSeparator
            = rCharacter == u" " || rCharacter == u"\t" || rCharacter == u"\n";
        if (!bSeparator && nAdvance > 0.0)
        {
            basegfx::B2DPolyPolygon aShape = emphasisMarkShape(eStyle, nSize);
            aShape.transform(basegfx::utils::createTranslateB2DHomMatrix(
                nX + (nAdvance - nSize) / 2.0, nTop));
            aMarks.append(aShape);
        }
        nX += nAdvance;
    }
    if (!aMarks.count())
        return;

    basegfx::B2DHomMatrix aMatrix(rRotation);
    aMatrix.set(0, 2, rBaseline.getX());
    aMatrix.set(1, 2, rBaseline.getY());
    aMarks.transform(aMatrix);

    // The ring of the circle mark is the gap between two circles, which needs
    // the even-odd rule like the VCL polygon fill.
    MapperState aFill(rState);
    aFill.fillColor = rState.textColor;
    aFill.lineColor = COL_TRANSPARENT;
    addPath(aMarks, aFill, true, false, 0.0, {}, LineCap::Butt, LineJoin::Miter,
            eStyle == FontEmphasisMark::Circle);
}

void MetaFileMapper::Impl::addTextLineAction(const Point& rStart, double nWidth,
                                             FontStrikeout eStrikeout, FontLineStyle eUnderline,
                                             FontLineStyle eOverline, const MapperState& rState)
{
    if (nWidth <= 0.0)
        return;
    FontMetric aMetric;
    vcl::Font aFontMM;
    if (!fontMetrics(rState, aMetric, aFontMM))
        return;
    const PixelMetrics aPixels = decorationPixels(aFontMM);
    const TextLineMetrics aLineMetrics = textLineMetrics(aMetric, rState.font, aPixels);
    const double nOrientation = rState.font.GetOrientation().get() * 0.1 * M_PI / 180.0;
    // OutputDevice::DrawTextLine() always passes bUnderlineAbove = false.
    addTextLines({ { 0.0, nWidth } }, eUnderline, eOverline, eStrikeout, aLineMetrics,
                 rotationMatrix(nOrientation), toMM(rStart, rState.mapMode), rState, false,
                 aPixels);
}

bool MetaFileMapper::Impl::addVerticalTextObject(
    const OUString& rText, const std::vector<OUString>& rCharacters,
    const std::vector<double>& rAdvances, const basegfx::B2DPoint& rBaseline, double nAscent,
    double nDescent, double nSize, double nCharScale, const ::Color& rTextColor,
    const vcl::Font& rFont, const MapperState& rState)
{
    if (rText.isEmpty() || rCharacters.empty() || rCharacters.size() != rAdvances.size())
        return false;

    // The recorded point is the origin of the column and the run advances
    // downwards along it; the OFD form keeps that axis (ReadDirection 90 with one
    // DeltaY per character) and turns the glyphs with CharDirection.  Rotated
    // glyphs sit with their baseline on the axis, upright glyphs are centred in
    // their character cell, which VCL shifts towards the ascent side of the axis
    // (the vertical origin of the glyph).  Both stay inside the box
    // [axis - descent, axis + ascent].
    const double nPad = std::max(0.25, std::max(nSize, 1.0) * 0.05);
    const double nAcross = nAscent + nDescent + 2.0 * nPad;
    const double nAxis = nPad + nDescent;
    const double nCentre = (nAscent - nDescent) / 2.0;
    const int nRotatedDirection = ofdAngle(rFont.GetOrientation());
    const int nUprightDirection = ofdAngle(rFont.GetOrientation() + 900_deg10);

    size_t nIndex = 0;
    double nCumulative = 0.0;
    while (nIndex < rCharacters.size())
    {
        sal_Int32 nPosition = 0;
        const bool bUpright
            = isUprightVerticalGlyph(rCharacters[nIndex].iterateCodePoints(&nPosition));
        const int nCharDirection = bUpright ? nUprightDirection : nRotatedDirection;
        const double nCell = rAdvances[nIndex];
        size_t nEnd = nIndex + 1;
        double nLength = nCell;
        while (nEnd < rCharacters.size())
        {
            sal_Int32 nNext = 0;
            const bool bNextUpright
                = isUprightVerticalGlyph(rCharacters[nEnd].iterateCodePoints(&nNext));
            if ((bNextUpright ? nUprightDirection : nRotatedDirection) != nCharDirection)
                break;
            // Upright glyphs are centred in their cell, so a group can only
            // share one across position while the cells are about the same size;
            // everything else carries its own DeltaY entry.
            if (bUpright && std::abs(rAdvances[nEnd] - nCell) > 0.02)
                break;
            nLength += rAdvances[nEnd];
            ++nEnd;
        }

        TextObject aObject;
        aObject.placement.x = rBaseline.getX() - nAxis;
        aObject.placement.y = rBaseline.getY() + nCumulative - nPad;
        aObject.placement.width = nAcross;
        aObject.placement.height = std::max(nLength, 0.1) + 2.0 * nPad;
        // A dry run only collects the ranges; the remaining groups of the run
        // still have to be visited, so this is not a reason to stop.
        if (collectOnly(basegfx::B2DRange(aObject.placement.x, aObject.placement.y,
                                          aObject.placement.x + aObject.placement.width,
                                          aObject.placement.y + aObject.placement.height),
                        rState))
        {
            nCumulative += nLength;
            nIndex = nEnd;
            continue;
        }

        TextCode aCode;
        if (bUpright)
        {
            aCode.x = nAxis + nCentre - nCell / 2.0;
            aCode.y = nPad + nCentre + nCell / 2.0;
        }
        else
        {
            aCode.x = nAxis;
            aCode.y = nPad;
        }
        TextObjectExtension aExtension;
        aExtension.run.readDirection = 90;
        aExtension.run.charDirection = nCharDirection;
        aExtension.codes.resize(1);
        for (size_t i = nIndex; i < nEnd; ++i)
        {
            aCode.text += rCharacters[i];
            aExtension.codes.front().verticalAdvances.push_back(rAdvances[i]);
        }

        aObject.run.familyName = familyNameOf(rFont, rText);
        aObject.run.size = nSize;
        aObject.run.charScale = nCharScale;
        aObject.run.bold = rFont.GetWeight() >= WEIGHT_BOLD;
        aObject.run.italic = rFont.GetItalic() != ITALIC_NONE;
        aObject.run.codes.push_back(std::move(aCode));
        aObject.fill = toColor(rTextColor);
        if (!aObject.fill.visible)
            aObject.fill = toColor(COL_BLACK);
        aObject.alpha = rState.alpha;
        aObject.clips = localClips(rState, aObject.placement);
        package.addText(aObject, aExtension);
        ++mapped;

        nCumulative += nLength;
        nIndex = nEnd;
    }
    return true;
}

void MetaFileMapper::Impl::addTextObject(const OUString& rText,
                                         const basegfx::B2DPoint& rBaseline,
                                         const std::vector<double>& rAdvances,
                                         const MapperState& rState)
{
    if (rText.isEmpty())
        return;
    const vcl::Font& rFont = rState.font;
    // Outlined text (Draw's "outline font") is painted as glyph contours, but
    // VCL still draws its text lines and emphasis marks in
    // OutputDevice::ImplDrawTextDirect(), so the decorations below are shared by
    // both representations of the run.
    const bool bOutline = rFont.IsOutline();
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
    const vcl::Font aMMFont = fontToMM(rFont, rState.mapMode);
    aDevice->SetFont(aMMFont);
    const FontMetric aMetric = aDevice->GetFontMetric();
    // The decoration metrics are computed from whole device pixels of the
    // recording device; without a known resolution the mapper keeps the
    // historical 1/300 inch pixel.
    const PixelMetrics aPixelMetrics = decorationPixels(aMMFont);
    const double nAscent = std::abs(aMetric.GetAscent()) * constMMPerLogical;
    const double nDescent = std::abs(aMetric.GetDescent()) * constMMPerLogical;
    const double nSize = std::abs(aMMFont.GetFontSize().Height()) * constMMPerLogical;
    if (nSize <= 0.0)
        return;

    // The glyphs of the run are drawn by the reader, so the horizontal scaling
    // of the recorded font has to be passed on as HScale.  The advances below
    // are the widths VCL recorded for the scaled font and must not be scaled
    // again.
    const double nCharScale = charScaleOf(aMMFont);

    std::vector<double> aAdvances = rAdvances;
    if (aAdvances.size() != static_cast<size_t>(rText.getLength()))
    {
        KernArray aPositions;
        aDevice->GetTextArray(rText, &aPositions);
        aAdvances = toAdvances(aPositions, constMMPerLogical);
        aAdvances.resize(static_cast<size_t>(rText.getLength()), 0.0);
    }

    // OFD advances are per character, so surrogate pairs are merged.
    OUString aText;
    std::vector<OUString> aCharacters;
    std::vector<double> aCharacterAdvances;
    {
        const sal_Unicode* pData = rText.getStr();
        sal_Int32 i = 0;
        while (i < rText.getLength())
        {
            double nAdvance = aAdvances[size_t(i)];
            sal_Int32 nLength = 1;
            if (pData[i] >= 0xd800 && pData[i] <= 0xdbff && i + 1 < rText.getLength()
                && pData[i + 1] >= 0xdc00 && pData[i + 1] <= 0xdfff)
            {
                nAdvance += aAdvances[size_t(i) + 1];
                nLength = 2;
            }
            const OUString aCharacter = rText.copy(i, nLength);
            aText += aCharacter;
            aCharacters.push_back(aCharacter);
            aCharacterAdvances.push_back(nAdvance);
            i += nLength;
        }
    }
    if (aText.isEmpty())
        return;

    distributeLigatureAdvances(aText, aCharacters, aCharacterAdvances, *aDevice,
                               getBreakIterator());
    // The glyph outline paths of the shadow, relief and outline effects are
    // placed with the advances of the run as well; a surrogate pair carries its
    // advance on its first UTF-16 unit.  Without that the copy used the natural
    // advances of the font and drifted away from text laid out with a recorded
    // DX array or STRETCHTEXT.
    const std::vector<double> aCodeUnitAdvances
        = toCodeUnitAdvances(aCharacters, aCharacterAdvances);
    double nTextWidth = 0.0;
    for (double nAdvance : aCharacterAdvances)
        nTextWidth += nAdvance;

    const double nOrientation = rFont.GetOrientation().get() * 0.1 * M_PI / 180.0;
    const basegfx::B2DHomMatrix aRotation(rotationMatrix(nOrientation));
    const TextLineMetrics aLineMetrics = textLineMetrics(aMetric, rFont, aPixelMetrics);

    // Text colour and the offset copy of the shadow and relief effects.  VCL
    // draws those as extra glyph runs in ImplDrawSpecialText(); the OFD export
    // keeps the run selectable by drawing the copy as filled glyph outlines.
    ::Color aTextColor = rState.textColor == COL_TRANSPARENT ? COL_BLACK : rState.textColor;
    ::Color aCopyColor = COL_TRANSPARENT;
    basegfx::B2DPoint aCopyOffset(0.0, 0.0);
    if (rFont.GetRelief() != FontRelief::NONE)
    {
        // Black text is drawn white with a grey offset copy, the way VCL
        // implements the relief effect (see ImplDrawSpecialText()).
        aCopyColor = COL_LIGHTGRAY;
        if (aTextColor == COL_BLACK)
            aTextColor = COL_WHITE;
        if (aTextColor == COL_WHITE)
            aCopyColor = COL_BLACK;
        double nOffset = std::max(0.12, nSize / 60.0);
        if (rFont.GetRelief() == FontRelief::Engraved)
            nOffset = -nOffset;
        aCopyOffset = basegfx::B2DPoint(nOffset, nOffset);
    }
    else if (rFont.IsShadow())
    {
        aCopyColor
            = (aTextColor == COL_BLACK || aTextColor.GetLuminance() < 8) ? COL_LIGHTGRAY : COL_BLACK;
        const double nOffset = std::max(3.0 * constTextLinePixelMM, nSize / 24.0);
        aCopyOffset = basegfx::B2DPoint(nOffset, nOffset);
    }
    MapperState aTextState(rState);
    aTextState.textColor = aTextColor;

    // Background of the text run: VCL fills the box from the ascent down to the
    // descent when the font has a text fill colour.
    if (rState.textFillColor != COL_TRANSPARENT && nTextWidth > 0.0
        && nAscent + nDescent > 0.0)
    {
        basegfx::B2DPolyPolygon aBackground;
        aBackground.append(basegfx::utils::createPolygonFromRect(
            basegfx::B2DRange(0.0, -nAscent, nTextWidth, nDescent)));
        basegfx::B2DHomMatrix aMatrix(aRotation);
        aMatrix.set(0, 2, rBaseline.getX());
        aMatrix.set(1, 2, rBaseline.getY());
        aBackground.transform(aMatrix);
        MapperState aFillState(rState);
        aFillState.fillColor = rState.textFillColor;
        aFillState.lineColor = COL_TRANSPARENT;
        addPath(aBackground, aFillState, true, false, 0.0);
    }

    // The offset copy is painted below the text, as in VCL.
    if (aCopyColor != COL_TRANSPARENT)
    {
        basegfx::B2DPolyPolygon aCopy;
        const basegfx::B2DPoint aCopyBaseline = rBaseline + aCopyOffset;
        if (glyphOutlines(rText, aCopyBaseline, rState, aCopy, &aCodeUnitAdvances))
        {
            MapperState aCopyState(rState);
            aCopyState.textColor = aCopyColor;
            aCopyState.fillColor = COL_TRANSPARENT;
            aCopyState.lineColor = COL_TRANSPARENT;
            if (bOutline)
            {
                // The copy of an outlined run is an outline again, not a fill.
                addGlyphOutlines(rText, aCopyBaseline, aCopyState, &aCodeUnitAdvances);
            }
            else
            {
                aCopyState.fillColor = aCopyColor;
                addPath(aCopy, aCopyState, true, false, 0.0);
            }
        }
        else
        {
            degrade(u"text-decoration"_ustr,
                    u"the glyph outlines of the text shadow are not available"_ustr);
        }
    }

    if (bOutline)
    {
        MapperState aOutlineState(rState);
        aOutlineState.textColor = aTextColor;
        addGlyphOutlines(rText, rBaseline, aOutlineState, &aCodeUnitAdvances);
    }
    else if (isSymbolGlyphRun(rFont, aText)
             && addSymbolOutlines(aText, aCodeUnitAdvances, rBaseline, aTextState))
    {
        // The run is a private use symbol glyph (Writer/Impress bullet,
        // Wingdings text) and is now a filled path; see isSymbolGlyphRun().
    }
    else if (isVerticalRun(rFont)
             && addVerticalTextObject(aText, aCharacters, aCharacterAdvances, rBaseline, nAscent,
                                     nDescent, nSize, nCharScale, aTextColor, rFont, rState))
    {
        // A vertical run keeps its own column layout; see
        // addVerticalTextObject().
    }
    else
    {
        const double nPad = std::max(0.25, std::max(nSize, 1.0) * 0.05);
        const double nLocalWidth = std::max(nTextWidth, 0.1) + 2.0 * nPad;
        const double nLocalHeight = nAscent + nDescent + 2.0 * nPad;
        const basegfx::B2DPoint aLocalBaseline(nPad, nPad + nAscent);

        // page = Boundary.topLeft + CTM * local.  Pick the local box, then place its
        // rotated axis aligned box on the page; the baseline stays the anchor of the
        // glyph positions.
        const basegfx::B2DPoint aCorners[4] = { basegfx::B2DPoint(0.0, 0.0),
                                                basegfx::B2DPoint(nLocalWidth, 0.0),
                                                basegfx::B2DPoint(nLocalWidth, nLocalHeight),
                                                basegfx::B2DPoint(0.0, nLocalHeight) };
        double nMinX = std::numeric_limits<double>::max();
        double nMinY = nMinX;
        double nMaxX = -nMinX;
        double nMaxY = -nMinX;
        for (const auto& rCorner : aCorners)
        {
            const basegfx::B2DPoint aMapped = aRotation * rCorner;
            nMinX = std::min(nMinX, aMapped.getX());
            nMinY = std::min(nMinY, aMapped.getY());
            nMaxX = std::max(nMaxX, aMapped.getX());
            nMaxY = std::max(nMaxY, aMapped.getY());
        }
        // Shift the local box so that its rotated page box starts at the
        // anchor and is exactly the Boundary: page = Boundary.topLeft + CTM *
        // local then maps the whole run into the Boundary, so a reader that
        // draws the object inside its Boundary keeps the text.  The shift is
        // expressed in the local coordinates of the object; the resulting local
        // box is the pre-image of the Boundary under the CTM.
        const basegfx::B2DPoint aPageShift(nMinX, nMinY);
        const basegfx::B2DPoint aLocalShift = rotationMatrix(-nOrientation) * aPageShift;

        Placement aPlacement;
        const basegfx::B2DPoint aShiftedBaseline = aLocalBaseline - aLocalShift;
        const basegfx::B2DPoint aAnchor = rBaseline - (aRotation * aLocalBaseline) + aPageShift;
        aPlacement.x = aAnchor.getX();
        aPlacement.y = aAnchor.getY();
        aPlacement.width = nMaxX - nMinX;
        aPlacement.height = nMaxY - nMinY;
        if (std::abs(nOrientation) > 1e-9)
        {
            aPlacement.ctm = { aRotation.get(0, 0), aRotation.get(1, 0), aRotation.get(0, 1),
                               aRotation.get(1, 1), 0.0, 0.0 };
        }

        // A run of RTL text is recorded in logical order with cumulative, left
        // to right DX positions, while VCL paints it from its origin leftwards.
        // OFD has ReadDirection for exactly that, the run starts at the recorded
        // point and advances against the local x axis.  Every character gets its
        // own TextCode, because the advance that OFD applies after a character
        // is the width of the *next* one in visual order.
        //
        // Where the recorded point is depends on who recorded the run, and VCL
        // says so itself: `ComplexTextLayoutFlags::TextOriginLeft` marks a run
        // whose point is the left edge of its advance box, everything else is
        // recorded from its right edge.  Writer records RTL portions at the line
        // end (no origin flag, BiDiRtl|BiDiStrong), while EditEngine -- Draw and
        // Impress -- always sets `TextOriginLeft` (`ImpEditEngine::ImplInitLayoutMode()`,
        // `Outliner`), so their RTL runs start at the left edge.  Only the latter
        // need no shift; subtracting the run width from a left origin moves the
        // text one run width to the left of where VCL paints it.
        const bool bRtl = std::abs(nOrientation) < 1e-9
                          && (rState.layoutMode & vcl::text::ComplexTextLayoutFlags::BiDiRtl)
                                 != vcl::text::ComplexTextLayoutFlags::Default
                          && isRtlText(aText);
        const bool bTextOriginLeft
            = (rState.layoutMode & vcl::text::ComplexTextLayoutFlags::TextOriginLeft)
              != vcl::text::ComplexTextLayoutFlags::Default;
        if (bRtl && !bTextOriginLeft)
            aPlacement.x -= nTextWidth;

        TextObject aObject;
        aObject.placement = aPlacement;
        if (collectOnly(basegfx::B2DRange(aPlacement.x, aPlacement.y, aPlacement.x + aPlacement.width,
                                          aPlacement.y + aPlacement.height),
                        rState))
            return;
        TextObjectExtension aExtension;
        if (bRtl)
        {
            aExtension.run.readDirection = 180;
            double nCumulative = 0.0;
            for (size_t i = 0; i < aCharacters.size(); ++i)
            {
                nCumulative += aCharacterAdvances[i];
                TextCode aCode;
                aCode.text = aCharacters[i];
                aCode.x = aShiftedBaseline.getX() + nTextWidth - nCumulative;
                aCode.y = aShiftedBaseline.getY();
                aObject.run.codes.push_back(std::move(aCode));
            }
        }
        else
        {
            TextCode aCode;
            aCode.text = aText;
            aCode.x = aShiftedBaseline.getX();
            aCode.y = aShiftedBaseline.getY();
            aCode.advances = aCharacterAdvances;
            aObject.run.codes.push_back(std::move(aCode));
        }
        aObject.run.familyName = familyNameOf(rFont, aText);
        aObject.run.size = nSize;
        aObject.run.charScale = nCharScale;
        aObject.run.bold = rFont.GetWeight() >= WEIGHT_BOLD;
        aObject.run.italic = rFont.GetItalic() != ITALIC_NONE;
        aObject.fill = toColor(aTextColor);
        if (!aObject.fill.visible)
            aObject.fill = toColor(COL_BLACK);
        aObject.alpha = rState.alpha;

        aObject.clips = localClips(rState, aPlacement);
        if (bRtl)
            package.addText(aObject, aExtension);
        else
            package.addText(aObject);
        ++mapped;
    }

    // Underline, overline, strikeout and emphasis marks.  VCL paints the text
    // lines directly to the device in ImplDrawTextLines(), so the metafile has
    // no drawing operations for them; the font action and the text line colours
    // carry every attribute.  The geometry is derived from the font metrics and
    // from the advances of this run.
    std::vector<std::pair<double, double>> aSegments;
    if (rFont.IsWordLineMode())
    {
        // VCL underlines every word of the run instead of the whole run.  The
        // words are walked over the merged characters, so a surrogate pair or a
        // ligature cluster is never split at one of its UTF-16 units and the
        // space between two words is skipped exactly once.
        double nStart = 0.0;
        double nWidth = 0.0;
        const size_t nLength = std::min(aCharacters.size(), aCharacterAdvances.size());
        for (size_t i = 0; i < nLength; ++i)
        {
            const OUString& rCharacter = aCharacters[i];
            const bool bSeparator
                = rCharacter == u" " || rCharacter == u"\t" || rCharacter == u"\n";
            if (bSeparator)
            {
                if (nWidth > 0.0)
                    aSegments.emplace_back(nStart, nStart + nWidth);
                nStart += nWidth + aCharacterAdvances[i];
                nWidth = 0.0;
            }
            else
                nWidth += aCharacterAdvances[i];
        }
        if (nWidth > 0.0)
            aSegments.emplace_back(nStart, nStart + nWidth);
    }
    else if (nTextWidth > 0.0)
        aSegments.emplace_back(0.0, nTextWidth);

    if (!aSegments.empty())
        addTextLines(aSegments, rFont.GetUnderline(), rFont.GetOverline(), rFont.GetStrikeout(),
                     aLineMetrics, aRotation, rBaseline, aTextState, rFont.IsUnderlineAbove(),
                     aPixelMetrics);

    if ((rFont.GetEmphasisMark() & FontEmphasisMark::Style) != FontEmphasisMark::NONE)
        addEmphasisMarks(aCharacters, aCharacterAdvances, aLineMetrics, rFont, aPixelMetrics,
                         aRotation, rBaseline, aTextState);
}

void MetaFileMapper::Impl::processAction(const MetaAction& rAction, MapperState& rState,
                                         int nDepth)
{
    statistics.actions[int(rAction.GetType())] += 1;
    switch (rAction.GetType())
    {
        case MetaActionType::MAPMODE:
        {
            const auto& rMapMode = static_cast<const MetaMapModeAction&>(rAction);
            if (!applyMapMode(rMapMode.GetMapMode(), rState))
            {
                if (rState.groupOrigin)
                {
                    groupUnmappable = true;
                    return;
                }
                degrade(u"mapmode"_ustr,
                        u"the map mode of the recording has no usable scale"_ustr);
            }
            return;
        }
        case MetaActionType::PUSH:
            stateStack.push_back(rState);
            return;
        case MetaActionType::POP:
            if (!stateStack.empty())
            {
                rState = stateStack.back();
                stateStack.pop_back();
            }
            return;
        case MetaActionType::LAYOUTMODE:
        {
            // The layout mode decides whether a run of RTL text is laid out
            // right to left; everything else about it is a device hint.
            const auto& rLayout = static_cast<const MetaLayoutModeAction&>(rAction);
            rState.layoutMode = rLayout.GetLayoutMode();
            return;
        }
        case MetaActionType::COMMENT:
        case MetaActionType::TEXTALIGN:
        case MetaActionType::TEXTLANGUAGE:
        case MetaActionType::REFPOINT:
        case MetaActionType::PIXEL:
        case MetaActionType::POINT:
            // No OFD counterpart: these only describe device state or hints.
            ++skipped;
            return;
        case MetaActionType::TEXTLINECOLOR:
        {
            // The decoration colours are device state like TEXTCOLOR; the
            // underline and overline of a run use them when they are set and
            // fall back to the text colour otherwise.
            const auto& rLine = static_cast<const MetaTextLineColorAction&>(rAction);
            rState.textLineColor = rLine.IsSetting() ? rLine.GetColor() : COL_TRANSPARENT;
            return;
        }
        case MetaActionType::OVERLINECOLOR:
        {
            const auto& rOverline = static_cast<const MetaOverlineColorAction&>(rAction);
            rState.overlineColor = rOverline.IsSetting() ? rOverline.GetColor() : COL_TRANSPARENT;
            return;
        }
        case MetaActionType::TEXTFILLCOLOR:
        {
            // Background fill of the text, see OutputDevice::IsTextFillColor().
            const auto& rFill = static_cast<const MetaTextFillColorAction&>(rAction);
            rState.textFillColor = rFill.IsSetting() ? rFill.GetColor() : COL_TRANSPARENT;
            return;
        }
        case MetaActionType::TEXTLINE:
        {
            // Recorded by OutputDevice::DrawTextLine(): the decorations of an
            // already positioned piece of text.
            const auto& rLine = static_cast<const MetaTextLineAction&>(rAction);
            addTextLineAction(rLine.GetStartPoint(),
                              toMM(rLine.GetWidth(), rState.mapMode, false),
                              rLine.GetStrikeout(), rLine.GetUnderline(), rLine.GetOverline(),
                              rState);
            return;
        }
        case MetaActionType::LINECOLOR:
        {
            // OutputDevice::SetLineColor() without a colour records "no line"
            // with a black placeholder colour; the flag, not the colour,
            // decides whether the line is painted.
            const auto& rLine = static_cast<const MetaLineColorAction&>(rAction);
            rState.lineColor = rLine.IsSetting() ? rLine.GetColor() : COL_TRANSPARENT;
            return;
        }
        case MetaActionType::FILLCOLOR:
        {
            const auto& rFill = static_cast<const MetaFillColorAction&>(rAction);
            rState.fillColor = rFill.IsSetting() ? rFill.GetColor() : COL_TRANSPARENT;
            return;
        }
        case MetaActionType::TEXTCOLOR:
            rState.textColor = static_cast<const MetaTextColorAction&>(rAction).GetColor();
            return;
        case MetaActionType::FONT:
        {
            const vcl::Font& rFont = static_cast<const MetaFontAction&>(rAction).GetFont();
            rState.font = rFont;
            // OutputDevice::SetFont() replaces the whole font, including the
            // fill colour that the text background uses.
            rState.textFillColor = rFont.IsTransparent() ? COL_TRANSPARENT : rFont.GetFillColor();
            return;
        }
        case MetaActionType::CLIPREGION:
            rState.clip.clear();
            rState.clip.push_back(
                toMM(static_cast<const MetaClipRegionAction&>(rAction).GetRegion(), rState.mapMode));
            return;
        case MetaActionType::ISECTRECTCLIPREGION:
        {
            const basegfx::B2DRange aRange = toMM(
                static_cast<const MetaISectRectClipRegionAction&>(rAction).GetRect(),
                rState.mapMode);
            basegfx::B2DPolygon aPolygon;
            aPolygon.append(basegfx::B2DPoint(aRange.getMinX(), aRange.getMinY()));
            aPolygon.append(basegfx::B2DPoint(aRange.getMaxX(), aRange.getMinY()));
            aPolygon.append(basegfx::B2DPoint(aRange.getMaxX(), aRange.getMaxY()));
            aPolygon.append(basegfx::B2DPoint(aRange.getMinX(), aRange.getMaxY()));
            aPolygon.setClosed(true);
            basegfx::B2DPolyPolygon aClip;
            aClip.append(aPolygon);
            rState.clip.push_back(std::move(aClip));
            return;
        }
        case MetaActionType::ISECTREGIONCLIPREGION:
            rState.clip.push_back(
                toMM(static_cast<const MetaISectRegionClipRegionAction&>(rAction).GetRegion(),
                     rState.mapMode));
            return;
        case MetaActionType::MOVECLIPREGION:
        {
            const auto& rMove = static_cast<const MetaMoveClipRegionAction&>(rAction);
            if (!rState.clip.empty())
            {
                basegfx::B2DPolyPolygon aMoved(rState.clip.back());
                aMoved.transform(basegfx::utils::createTranslateB2DHomMatrix(
                    toMM(rMove.GetHorzMove(), rState.mapMode, false),
                    toMM(rMove.GetVertMove(), rState.mapMode, true)));
                rState.clip.back() = std::move(aMoved);
            }
            return;
        }
        case MetaActionType::POLYLINE:
        {
            const auto& rPolyLine = static_cast<const MetaPolyLineAction&>(rAction);
            basegfx::B2DPolyPolygon aGeometry;
            aGeometry.append(toMM(rPolyLine.GetPolygon(), rState.mapMode));
            const LineInfo& rLineInfo = rPolyLine.GetLineInfo();
            const bool bStroke = rLineInfo.GetStyle() != LineStyle::NONE;
            addPath(aGeometry, rState, false, bStroke,
                    toMMLength(rLineInfo.GetWidth(), rState.mapMode, true),
                    lineDashPattern(rLineInfo, rState.mapMode), lineCapOf(rLineInfo));
            return;
        }
        case MetaActionType::POLYGON:
        {
            const auto& rPolygon = static_cast<const MetaPolygonAction&>(rAction);
            basegfx::B2DPolyPolygon aGeometry;
            aGeometry.append(toMM(rPolygon.GetPolygon(), rState.mapMode));
            addPath(aGeometry, rState, true, false, 0.0);
            return;
        }
        case MetaActionType::POLYPOLYGON:
        {
            const auto& rPolyPolygon = static_cast<const MetaPolyPolygonAction&>(rAction);
            addPath(toMM(rPolyPolygon.GetPolyPolygon(), rState.mapMode), rState, true, false, 0.0);
            return;
        }
        case MetaActionType::RECT:
        {
            const basegfx::B2DRange aRange
                = toMM(static_cast<const MetaRectAction&>(rAction).GetRect(), rState.mapMode);
            basegfx::B2DPolyPolygon aGeometry;
            aGeometry.append(basegfx::utils::createPolygonFromRect(aRange));
            addPath(aGeometry, rState, true, false, 0.0);
            return;
        }
        case MetaActionType::ROUNDRECT:
        {
            const auto& rRoundRect = static_cast<const MetaRoundRectAction&>(rAction);
            const basegfx::B2DRange aRange = toMM(rRoundRect.GetRect(), rState.mapMode);
            basegfx::B2DPolyPolygon aGeometry;
            aGeometry.append(basegfx::utils::createPolygonFromRect(
                aRange, std::max(0.0, toMM(rRoundRect.GetHorzRound(), rState.mapMode, false)),
                std::max(0.0, toMM(rRoundRect.GetVertRound(), rState.mapMode, true))));
            addPath(aGeometry, rState, true, false, 0.0);
            return;
        }
        case MetaActionType::ELLIPSE:
        {
            const basegfx::B2DRange aRange
                = toMM(static_cast<const MetaEllipseAction&>(rAction).GetRect(), rState.mapMode);
            const basegfx::B2DPoint aCenter((aRange.getMinX() + aRange.getMaxX()) / 2.0,
                                           (aRange.getMinY() + aRange.getMaxY()) / 2.0);
            basegfx::B2DPolyPolygon aGeometry;
            aGeometry.append(basegfx::utils::createPolygonFromEllipse(
                aCenter, aRange.getWidth() / 2.0, aRange.getHeight() / 2.0));
            addPath(aGeometry, rState, true, false, 0.0);
            return;
        }
        case MetaActionType::ARC:
        case MetaActionType::PIE:
        case MetaActionType::CHORD:
        {
            // VCL records the arc end points rather than angles; rasterise the
            // single primitive instead of approximating the segment.
            tools::Rectangle aRect;
            if (rAction.GetType() == MetaActionType::ARC)
                aRect = static_cast<const MetaArcAction&>(rAction).GetRect();
            else if (rAction.GetType() == MetaActionType::PIE)
                aRect = static_cast<const MetaPieAction&>(rAction).GetRect();
            else
                aRect = static_cast<const MetaChordAction&>(rAction).GetRect();
            GDIMetaFile aSub;
            aSub.AddAction(rAction.Clone());
            aSub.SetPrefMapMode(rState.mapMode);
            rasterize(aSub, toMM(aRect, rState.mapMode), rState, u"arc"_ustr);
            return;
        }
        case MetaActionType::LINE:
        {
            const auto& rLine = static_cast<const MetaLineAction&>(rAction);
            basegfx::B2DPolygon aPolygon;
            aPolygon.append(toMM(rLine.GetStartPoint(), rState.mapMode));
            aPolygon.append(toMM(rLine.GetEndPoint(), rState.mapMode));
            basegfx::B2DPolyPolygon aGeometry;
            aGeometry.append(aPolygon);
            const LineInfo& rLineInfo = rLine.GetLineInfo();
            const bool bStroke = rLineInfo.GetStyle() != LineStyle::NONE;
            addPath(aGeometry, rState, false, bStroke,
                    toMMLength(std::max<double>(1.0, rLineInfo.GetWidth()), rState.mapMode, true),
                    lineDashPattern(rLineInfo, rState.mapMode), lineCapOf(rLineInfo));
            return;
        }
        case MetaActionType::TEXT:
        {
            const auto& rText = static_cast<const MetaTextAction&>(rAction);
            addTextObject(rText.GetText().copy(rText.GetIndex(), rText.GetLen()),
                          toMM(rText.GetPoint(), rState.mapMode), {}, rState);
            return;
        }
        case MetaActionType::TEXTARRAY:
        {
            const auto& rArray = static_cast<const MetaTextArrayAction&>(rAction);
            const OUString aText = rArray.GetText().copy(rArray.GetIndex(), rArray.GetLen());
            std::vector<double> aAdvances;
            const KernArray& rDXArray = rArray.GetDXArray();
            if (static_cast<sal_Int32>(rDXArray.size()) == aText.getLength())
            {
                std::vector<double> aPositions(size_t(aText.getLength()));
                for (sal_Int32 i = 0; i < aText.getLength(); ++i)
                    aPositions[size_t(i)] = toMM(rDXArray[i], rState.mapMode, false);
                aAdvances = toAdvances(aPositions, 1.0);
            }
            addTextObject(aText, toMM(rArray.GetPoint(), rState.mapMode), aAdvances, rState);
            return;
        }
        case MetaActionType::STRETCHTEXT:
        {
            const auto& rText = static_cast<const MetaStretchTextAction&>(rAction);
            const OUString aText = rText.GetText().copy(rText.GetIndex(), rText.GetLen());
            std::vector<double> aAdvances;
            if (!aText.isEmpty())
                aAdvances.assign(size_t(aText.getLength()),
                                 toMM(rText.GetWidth(), rState.mapMode, false) / aText.getLength());
            addTextObject(aText, toMM(rText.GetPoint(), rState.mapMode), aAdvances, rState);
            return;
        }
        case MetaActionType::BMP:
        {
            const auto& rBmp = static_cast<const MetaBmpAction&>(rAction);
            addImageAt(rBmp.GetBitmap(), rBmp.GetPoint(), rState);
            return;
        }
        case MetaActionType::BMPEX:
        {
            const auto& rBmp = static_cast<const MetaBmpExAction&>(rAction);
            addImageAt(rBmp.GetBitmap(), rBmp.GetPoint(), rState);
            return;
        }
        case MetaActionType::BMPSCALE:
        {
            const auto& rBmp = static_cast<const MetaBmpScaleAction&>(rAction);
            const Size aSize = rBmp.GetSize();
            addImage(Bitmap(rBmp.GetBitmap()), toMMBox(rBmp.GetPoint(), aSize, rState.mapMode),
                     rState, aSize.Width() < 0, aSize.Height() < 0);
            return;
        }
        case MetaActionType::BMPEXSCALE:
        {
            const auto& rBmp = static_cast<const MetaBmpExScaleAction&>(rAction);
            const Size aSize = rBmp.GetSize();
            addImage(Bitmap(rBmp.GetBitmap()), toMMBox(rBmp.GetPoint(), aSize, rState.mapMode),
                     rState, aSize.Width() < 0, aSize.Height() < 0);
            return;
        }
        case MetaActionType::BMPSCALEPART:
        {
            const auto& rBmp = static_cast<const MetaBmpScalePartAction&>(rAction);
            addScalePart(Bitmap(rBmp.GetBitmap()), rBmp.GetSrcPoint(), rBmp.GetSrcSize(),
                         rBmp.GetDestPoint(), rBmp.GetDestSize(), rState);
            return;
        }
        case MetaActionType::BMPEXSCALEPART:
        {
            const auto& rBmp = static_cast<const MetaBmpExScalePartAction&>(rAction);
            addScalePart(Bitmap(rBmp.GetBitmap()), rBmp.GetSrcPoint(), rBmp.GetSrcSize(),
                         rBmp.GetDestPoint(), rBmp.GetDestSize(), rState);
            return;
        }
        case MetaActionType::WALLPAPER:
        {
            const auto& rWallpaper = static_cast<const MetaWallpaperAction&>(rAction);
            const basegfx::B2DRange aRange = toMM(rWallpaper.GetRect(), rState.mapMode);
            const Wallpaper& rFill(rWallpaper.GetWallpaper());
            if (rFill.IsBitmap() && (rFill.GetStyle() == WallpaperStyle::Scale
                                     || rFill.GetStyle() == WallpaperStyle::Center))
            {
                degrade(u"wallpaper"_ustr, u"bitmap page background"_ustr);
                addImage(rFill.GetBitmap(), aRange, rState);
                return;
            }
            MapperState aFill(rState);
            aFill.fillColor = rFill.GetColor();
            basegfx::B2DPolyPolygon aGeometry;
            aGeometry.append(basegfx::utils::createPolygonFromRect(aRange));
            addPath(aGeometry, aFill, true, false, 0.0);
            if (rFill.IsBitmap() || rFill.IsGradient())
                degrade(u"wallpaper"_ustr, u"tiled or gradient page background"_ustr);
            return;
        }
        case MetaActionType::GRADIENT:
            // A continuous rectangular gradient becomes a path with an OFD
            // shading.  A stepped or elliptical one keeps the raster fallback:
            // OFD has no banded or elliptical shading, and dropping the bands
            // would change the appearance.
            if (!addGradientRect(static_cast<const MetaGradientAction&>(rAction), rState))
                rasterizeGradient(rAction, rState);
            return;
        case MetaActionType::GRADIENTEX:
        {
            // A gradient of its own polygon becomes a path of that polygon with
            // the same shading as a rectangular one.  A stepped or unsupported
            // style keeps the raster fallback, like the rectangular branch.
            switch (addGradientPoly(static_cast<const MetaGradientExAction&>(rAction), rState))
            {
                case PolygonGradient::Mapped:
                    // The path carries the shading, so the rest of the recorded
                    // sequence (the same shading again, clipped to the polygon)
                    // must not become a second object.
                    consumedXgradSequence = true;
                    return;
                case PolygonGradient::Empty:
                    // Nothing of the action is visible.  The repeated shading
                    // behind it paints the same area, so the whole sequence is
                    // dropped instead of painting what the clip excludes.
                    consumedXgradSequence = true;
                    return;
                case PolygonGradient::Rasterise:
                {
                    // One replay of the action.  The rectangular gradient
                    // behind it paints the same pixels a second time, so the
                    // rest of the sequence is dropped when the replay really
                    // produced an object.
                    const sal_Int32 nMappedBefore = mapped;
                    rasterizeGradient(rAction, rState);
                    if (mapped != nMappedBefore)
                        consumedXgradSequence = true;
                    // A replay without an object had nothing drawable of its
                    // own, so the rest of the recorded sequence stays and its
                    // rectangular gradient can still paint what the action could
                    // not.
                    return;
                }
            }
            return;
        }
        case MetaActionType::HATCH:
        case MetaActionType::MASK:
        case MetaActionType::MASKSCALE:
        case MetaActionType::MASKSCALEPART:
        case MetaActionType::EPS:
        {
            // The same applies to a hatch, a mask and an embedded EPS: the
            // operation knows the area it affects, the clip only limits it.
            basegfx::B2DRange aRange
                = actionTargetRange(rAction, rState.mapMode, recordedDPIX, recordedDPIY);
            if (!isUsable(aRange) || aRange.isEmpty())
            {
                if (rAction.GetType() == MetaActionType::EPS)
                    aRange = pageRange();
                else
                {
                    degrade(u"unsupported-action"_ustr,
                            u"the recorded operation has no target area"_ustr);
                    return;
                }
            }
            GDIMetaFile aSub;
            if (rAction.GetType() == MetaActionType::MASK)
            {
                // MetaMaskAction::Execute() derives the destination size from
                // the bitmap pixels with the DPI of the device it runs on.  On
                // the 300 dpi replay buffer that is not the recording DPI, so
                // replay the mask with the size its recording device used.
                const auto& rMask = static_cast<const MetaMaskAction&>(rAction);
                Size aLogicalSize;
                if (maskLogicalSize(rMask.GetBitmap().GetSizePixel(), rState.mapMode,
                                    recordedDPIX, recordedDPIY, aLogicalSize))
                {
                    aSub.AddAction(new MetaMaskScaleAction(rMask.GetPoint(), aLogicalSize,
                                                           rMask.GetBitmap(), rMask.GetColor()));
                }
                else
                    aSub.AddAction(rAction.Clone());
            }
            else
                aSub.AddAction(rAction.Clone());
            aSub.SetPrefMapMode(rState.mapMode);
            rasterize(aSub, aRange, rState, u"unsupported-action"_ustr);
            return;
        }
        case MetaActionType::Transparent:
        {
            const auto& rTransparent = static_cast<const MetaTransparentAction&>(rAction);
            MapperState aState(rState);
            aState.alpha = rState.alpha
                           * (1.0
                              - std::clamp<double>(rTransparent.GetTransparence(), 0.0, 100.0)
                                    / 100.0);
            addPath(toMM(rTransparent.GetPolyPolygon(), rState.mapMode), aState, true, false, 0.0);
            return;
        }
        case MetaActionType::FLOATTRANSPARENT:
        {
            const auto& rTransparent = static_cast<const MetaFloatTransparentAction&>(rAction);
            const ::Gradient& rGradient = rTransparent.GetGradient();
            // VCL masks the group with a greyscale gradient: the luminance of a
            // stop scaled by its intensity is the transparency of that stop, so
            // a uniform mask can be expressed as an alpha value.
            const sal_uInt8 nStartTransparency
                = maskTransparency(rGradient.GetStartColor(), rGradient.GetStartIntensity());
            const sal_uInt8 nEndTransparency
                = maskTransparency(rGradient.GetEndColor(), rGradient.GetEndIntensity());
            const tools::Rectangle aTarget(rTransparent.GetPoint(), rTransparent.GetSize());
            const basegfx::B2DRange aGroupRange = toMM(aTarget, rState.mapMode);
            const bool bUniform = nStartTransparency == nEndTransparency
                                  && !rTransparent.getSVGTransparencyColorStops();
            if (bUniform)
            {
                MapMode aGroupMapMode;
                if (!groupMapMode(rTransparent.GetGDIMetaFile(), aTarget, rState.mapMode,
                                  aGroupMapMode))
                {
                    degrade(u"transparency-group"_ustr,
                            u"the transparent group has no preferred size that could be scaled "
                            u"onto its target rectangle, so it is rasterised"_ustr);
                    rasterizeAction(rAction, aGroupRange, rState, u"transparency-fallback"_ustr);
                    return;
                }

                // VCL replays the content of the group on a buffer that covers the
                // target rectangle intersected with the page and with the clip of
                // the recording, and clips the content of the group to it.  The
                // origin of that buffer is the corner an absolute map mode inside
                // the group refers to, see applyMapMode().
                basegfx::B2DRange aBuffer = toMM(aTarget, rState.mapMode);
                const basegfx::B2DRange aVisible = clipRange(rState);
                if (isUsable(aVisible) && !aVisible.isEmpty())
                    aBuffer.intersect(aVisible);
                if (!isUsable(aBuffer) || aBuffer.isEmpty())
                    return; // nothing of the group is inside the page

                // The clip areas of the outer recording are page coordinates; the
                // group content is clipped in the same space, and a clip recorded
                // inside the group is converted with the map mode of the group.
                MapperState aGroup(rState);
                aGroup.mapMode = aGroupMapMode;
                aGroup.groupOrigin = basegfx::B2DPoint(aBuffer.getMinX(), aBuffer.getMinY());
                {
                    basegfx::B2DPolyPolygon aGroupClip;
                    aGroupClip.append(basegfx::utils::createPolygonFromRect(aBuffer));
                    aGroup.clip.push_back(std::move(aGroupClip));
                }

                // Count the objects of the group and find out whether they
                // overlap: a uniform mask applied to every object gives the same
                // result as the group composite as long as they do not cover
                // each other, and keeps the group as vector objects.  The probe
                // uses the same state as the real pass, so the ranges are the
                // page ranges the objects will really cover.
                const sal_Int32 nMappedBefore = mapped;
                const sal_Int32 nSkippedBefore = skipped;
                const bool bWasDryRun = dryRun;
                const bool bWasUnmappable = groupUnmappable;
                std::vector<basegfx::B2DRange> aOuterRanges;
                aOuterRanges.swap(objectRanges);
                dryRun = true;
                groupUnmappable = false;
                {
                    MapperState aProbe(aGroup);
                    processActions(rTransparent.GetGDIMetaFile(), aProbe, nDepth + 1);
                }
                std::vector<basegfx::B2DRange> aRanges;
                aRanges.swap(objectRanges);
                const bool bUnmappable = groupUnmappable;
                groupUnmappable = bWasUnmappable;
                dryRun = bWasDryRun;
                objectRanges.swap(aOuterRanges);
                mapped = nMappedBefore;
                skipped = nSkippedBefore;

                if (!bUnmappable)
                {
                    if (aRanges.empty())
                    {
                        // Nothing to draw: the group did not record any object.
                        return;
                    }
                    if (!anyOverlap(aRanges))
                    {
                        MapperState aInner(aGroup);
                        aInner.alpha
                            = rState.alpha * (1.0 - double(nStartTransparency) / 255.0);
                        processActions(rTransparent.GetGDIMetaFile(), aInner, nDepth + 1);
                        return;
                    }
                    degrade(u"transparency-group"_ustr,
                            u"overlapping objects of a transparent group are composited before the "
                            u"transparency is applied, so the group is rasterised"_ustr);
                }
                else
                {
                    degrade(u"transparency-group"_ustr,
                            u"a map mode inside the transparent group cannot be mapped onto the "
                            u"page, so the group is rasterised"_ustr);
                }
            }
            else
            {
                degrade(u"transparency-gradient"_ustr,
                        u"a transparency gradient has no vector counterpart in OFD and is "
                        u"replayed into an image"_ustr);
            }
            // Replay the complete operation, including the inner metafile, the
            // outer mask, the position and the size.
            rasterizeAction(rAction, aGroupRange, rState, u"transparency-fallback"_ustr);
            return;
        }
        default:
            // Unknown drawing operation: keep the page intact and report the
        // operation type once per page.
            degrade(u"unsupported-action-"_ustr
                        + OUString::number(static_cast<sal_Int32>(rAction.GetType())),
                    u"drawing operation "_ustr
                        + OUString::number(static_cast<sal_Int32>(rAction.GetType())));
            return;
    }
}

void MetaFileMapper::Impl::processActions(const GDIMetaFile& rMetaFile, MapperState& rState,
                                          int nDepth)
{
    if (nDepth > 8)
    {
        degrade(u"nesting"_ustr, u"nested drawing operations are too deep"_ustr);
        return;
    }
    const size_t nStackDepth = stateStack.size();
    // A nested metafile has its own XGRAD sequences: the flag of the caller must
    // survive the actions of the nested file.
    const bool bConsumedBefore = consumedXgradSequence;
    const size_t nCount = rMetaFile.GetActionSize();
    for (size_t i = 0; i < nCount; ++i)
    {
        MetaAction* pAction = rMetaFile.GetAction(i);
        if (!pAction)
            continue;
        // A gradient of a polygon is handled by its own action; the flag is
        // cleared for every action so that a nested metafile cannot consume the
        // sequence of its parent.
        consumedXgradSequence = false;
        processAction(*pAction, rState, nDepth);
        if (!consumedXgradSequence)
            continue;
        consumedXgradSequence = false;
        // VCL repeats the shading of a polygon gradient right behind the
        // GRADIENTEX action: a rectangular gradient on the bounding box of the
        // polygon, clipped to the polygon (ClipAndDrawGradientMetafile()).  The
        // polygon path already carries that shading, so the rest of the sequence
        // is dropped up to its end comment; without the end comment the recorded
        // sequence is not the expected one and every action is kept.
        size_t nEnd = i + 1;
        while (nEnd < nCount)
        {
            const MetaAction* pCandidate = rMetaFile.GetAction(nEnd);
            if (pCandidate && pCandidate->GetType() == MetaActionType::COMMENT
                && static_cast<const MetaCommentAction*>(pCandidate)->GetComment()
                       == "XGRAD_SEQ_END"_ostr)
                break;
            ++nEnd;
        }
        if (nEnd < nCount)
            i = nEnd;
    }
    consumedXgradSequence = bConsumedBefore;
    stateStack.resize(nStackDepth);
}

sal_Int32 MetaFileMapper::map(const GDIMetaFile& rMetaFile)
{
    MapperState aState;
    aState.mapMode = MapMode(MapUnit::Map100thMM);
    m_impl->processActions(rMetaFile, aState, 0);
    SAL_INFO("filter.ofd", "Page " << m_impl->pageIndex + 1 << ": " << m_impl->mapped
                                   << " object(s), " << m_impl->skipped << " skipped, "
                                   << m_impl->statistics.degraded.size() << " degraded kind(s)");
    if (std::getenv("LO_OFD_DEBUG"))
    {
        OStringBuffer aLine("ofd-mapper: actions");
        for (const auto& [nType, nCount] : m_impl->statistics.actions)
            aLine.append(" ").append(OString::number(nType)).append("=").append(
                OString::number(nCount));
        aLine.append(" | mapped=").append(OString::number(m_impl->mapped));
        for (const auto& [rKind, nCount] : m_impl->statistics.degraded)
            aLine.append(" | ").append(OUStringToOString(rKind, RTL_TEXTENCODING_UTF8)).append(
                "=").append(OString::number(nCount));
        fputs(aLine.getStr(), stderr);
        fputc('\n', stderr);
        fflush(stderr);
    }
    return m_impl->mapped;
}

MetaFileMapper::MetaFileMapper(Package& rPackage, sal_Int32 nPageIndex, double nPageWidthMM,
                               double nPageHeightMM, sal_Int32 nDPIX, sal_Int32 nDPIY)
    : m_impl(std::make_unique<Impl>(rPackage, nPageIndex, nPageWidthMM, nPageHeightMM, nDPIX,
                                   nDPIY))
{
}

MetaFileMapper::~MetaFileMapper() = default;
}
