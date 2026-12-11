/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/*
 * This file is part of the LibreOffice project.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#include <sal/config.h>

#include "metafilemapper.hxx"
#include "zipreader.hxx"

#include <filter/ofd/OfdPackage.hxx>

#include <i18nlangtag/lang.h>
#include <tools/fract.hxx>
#include <tools/mapunit.hxx>
#include <tools/stream.hxx>
#include <unotools/tempfile.hxx>
#include <vcl/font.hxx>
#include <vcl/gdimtf.hxx>
#include <vcl/kernarray.hxx>
#include <vcl/metric.hxx>
#include <vcl/outdev.hxx>
#include <vcl/vclptr.hxx>
#include <vcl/virdev.hxx>

#include <test/bootstrapfixture.hxx>

#include <cppunit/extensions/HelperMacros.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
constexpr ::Color aRed(0xff, 0x00, 0x00);
constexpr ::Color aBlue(0x00, 0x00, 0xff);
constexpr ::Color aGreen(0x00, 0xc0, 0x00);

/// Writer records its page in twips, so 14 pt is a font height of 280.
constexpr tools::Long constFontHeight = 280;
/// Baseline of the recorded pages, in twips (17.64 mm).
constexpr tools::Long constBaseline = 1000;

/** Writes one recorded page through the mapper and returns the page content of
    the resulting OFD package.  nDPIX/nDPIY are passed on as the resolution of
    the recording device; 0 keeps the historical 300 dpi approximation. */
std::string exportPage(const GDIMetaFile& rPage, sal_Int32 nDPIX = 0, sal_Int32 nDPIY = 0)
{
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    filter::ofd::Package aPackage;
    aPackage.startPage(210.0, 297.0);
    filter::ofd::MetaFileMapper aMapper(aPackage, 0, 210.0, 297.0, nDPIX, nDPIY);
    aMapper.map(rPage);
    aPackage.endPage();

    OUString aError;
    if (!aPackage.store(aTarget.GetURL(), aError))
        return {};

    std::string aPackageContent;
    if (!ofdtest::readAll(aTarget.GetURL(), aPackageContent))
        return {};
    return ofdtest::readPage(aPackageContent, 0);
}

vcl::Font decorationFont()
{
    vcl::Font aFont(u"Liberation Sans"_ustr, Size(0, constFontHeight));
    return aFont;
}

/** Records one text run the way Writer does: a FONT action, the device state
    the run needs, and the text itself. */
GDIMetaFile textPage(const vcl::Font& rFont, const OUString& rText,
                     const std::vector<tools::Long>& rDX,
                     const std::function<void(VirtualDevice&)>& rState = {})
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(1200, 1200));

    GDIMetaFile aPage;
    aPage.Record(aDevice.get());
    aDevice->Push();
    aDevice->SetMapMode(MapMode(MapUnit::MapTwip));
    aDevice->SetFont(rFont);
    if (rState)
        rState(*aDevice);
    const Point aBaseline(constBaseline, constBaseline);
    if (rDX.empty())
        aDevice->DrawText(aBaseline, rText);
    else
    {
        std::vector<double> aDXArray;
        for (const tools::Long nValue : rDX)
            aDXArray.push_back(double(nValue));
        const std::span<const sal_Bool> aKashida;
        aDevice->DrawTextArray(aBaseline, rText, aDXArray, aKashida, 0, rText.getLength());
    }
    aDevice->Pop();
    aPage.Stop();
    return aPage;
}

GDIMetaFile stretchedTextPage(const vcl::Font& rFont, const OUString& rText, sal_Int32 nWidth)
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(1200, 1200));

    GDIMetaFile aPage;
    aPage.Record(aDevice.get());
    aDevice->Push();
    aDevice->SetMapMode(MapMode(MapUnit::MapTwip));
    aDevice->SetFont(rFont);
    aDevice->DrawStretchText(Point(constBaseline, constBaseline), nWidth, rText);
    aDevice->Pop();
    aPage.Stop();
    return aPage;
}

std::vector<std::string> objectsOfKind(const std::string& rContent, std::string_view rKind)
{
    std::vector<std::string> aObjects;
    const std::string aOpen = "<ofd:" + std::string(rKind) + " ";
    const std::string aClose = "</ofd:" + std::string(rKind) + ">";
    size_t nPosition = 0;
    while ((nPosition = rContent.find(aOpen, nPosition)) != std::string::npos)
    {
        const size_t nEnd = rContent.find(aClose, nPosition);
        if (nEnd == std::string::npos)
            break;
        aObjects.push_back(rContent.substr(nPosition, nEnd + aClose.size() - nPosition));
        nPosition = nEnd + aClose.size();
    }
    return aObjects;
}

std::string attribute(const std::string& rObject, std::string_view rName)
{
    const std::string aName = " " + std::string(rName) + "=\"";
    const size_t nPosition = rObject.find(aName);
    if (nPosition == std::string::npos)
        return {};
    const size_t nStart = nPosition + aName.size();
    const size_t nEnd = rObject.find('"', nStart);
    if (nEnd == std::string::npos)
        return {};
    return rObject.substr(nStart, nEnd - nStart);
}

std::vector<double> numbers(std::string_view rText)
{
    std::vector<double> aValues;
    size_t nPosition = 0;
    while (nPosition < rText.size())
    {
        while (nPosition < rText.size()
               && (rText[nPosition] == ' ' || rText[nPosition] == '"'
                   || rText[nPosition] == '='))
            ++nPosition;
        const size_t nStart = nPosition;
        while (nPosition < rText.size()
               && (std::isdigit(static_cast<unsigned char>(rText[nPosition]))
                   || rText[nPosition] == '.' || rText[nPosition] == '-'))
            ++nPosition;
        if (nStart == nPosition)
            break;
        aValues.push_back(std::stod(std::string(rText.substr(nStart, nPosition - nStart))));
    }
    return aValues;
}

/// [x, y, width, height] of the Boundary of one object.
std::vector<double> boundary(const std::string& rObject)
{
    return numbers(attribute(rObject, "Boundary"));
}

/// Text content of one XML element, e.g. the AbbreviatedData of a path.
std::string elementText(const std::string& rObject, std::string_view rName)
{
    const std::string aOpen = "<ofd:" + std::string(rName) + ">";
    const std::string aClose = "</ofd:" + std::string(rName) + ">";
    const size_t nStart = rObject.find(aOpen);
    if (nStart == std::string::npos)
        return {};
    const size_t nBegin = nStart + aOpen.size();
    const size_t nEnd = rObject.find(aClose, nBegin);
    if (nEnd == std::string::npos)
        return {};
    return rObject.substr(nBegin, nEnd - nBegin);
}

size_t countCommands(const std::string& rObject, char cCommand)
{
    const std::string aData = elementText(rObject, "AbbreviatedData");
    size_t nCount = 0;
    for (size_t i = 0; i < aData.size(); ++i)
        if (aData[i] == cCommand && (i == 0 || aData[i - 1] == ' '))
            ++nCount;
    return nCount;
}

/// One command of a path with its coordinates, e.g. ('M', {x, y}).
struct PathCommand
{
    char op = '\0';
    std::vector<double> points;
};

std::vector<PathCommand> commandsOf(const std::string& rObject)
{
    std::istringstream aStream(elementText(rObject, "AbbreviatedData"));
    std::vector<PathCommand> aCommands;
    std::string aToken;
    while (aStream >> aToken)
    {
        if (aToken.size() == 1 && std::isalpha(static_cast<unsigned char>(aToken[0])))
        {
            PathCommand aCommand;
            aCommand.op = aToken[0];
            aCommands.push_back(std::move(aCommand));
        }
        else if (!aCommands.empty())
            aCommands.back().points.push_back(std::stod(aToken));
    }
    return aCommands;
}

/// RGB of one colour element, e.g. "StrokeColor" of a PathObject, in 0..255.
std::vector<double> colorAttribute(const std::string& rObject, std::string_view rName)
{
    const std::string aName = "<ofd:" + std::string(rName) + " ";
    const size_t nPosition = rObject.find(aName);
    if (nPosition == std::string::npos)
        return {};
    const size_t nEnd = rObject.find("/>", nPosition);
    if (nEnd == std::string::npos)
        return {};
    return numbers(attribute(rObject.substr(nPosition, nEnd - nPosition), "Value"));
}

/** One PathObject with one line: [x, y, width, height] of the boundary. */
std::vector<double> lineBoundary(const std::string& rContent)
{
    std::vector<std::string> aPaths = objectsOfKind(rContent, "PathObject");
    if (aPaths.empty())
        return {};
    return boundary(aPaths.front());
}

/// [x, y, width, height] of the only filled rectangle of the page content.
std::vector<double> filledRectBoundary(const std::string& rContent)
{
    for (const auto& rPath : objectsOfKind(rContent, "PathObject"))
    {
        if (attribute(rPath, "Fill") != "true" || attribute(rPath, "Stroke") != "false")
            continue;
        if (countCommands(rPath, 'M') != 1)
            continue;
        return boundary(rPath);
    }
    return {};
}

/** Ascent, descent and advance width of a run recorded in twips, in
    millimetres.  The mapper measures the same values from a 1/100 mm device
    (see MetaFileMapper::Impl::addTextObject()). */
struct MappedTextMetrics
{
    double ascent = 0.0;
    double descent = 0.0;
    double width = 0.0;
};

MappedTextMetrics mappedTextMetrics(const vcl::Font& rFont, const OUString& rText)
{
    constexpr double nMMPerLogical = 0.01;
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
    vcl::Font aMMFont(rFont);
    aMMFont.SetFontSize(OutputDevice::LogicToLogic(rFont.GetFontSize(), MapMode(MapUnit::MapTwip),
                                                   MapMode(MapUnit::Map100thMM)));
    aDevice->SetFont(aMMFont);
    const FontMetric aMetric = aDevice->GetFontMetric();
    return { std::abs(aMetric.GetAscent()) * nMMPerLogical,
             std::abs(aMetric.GetDescent()) * nMMPerLogical,
             aDevice->GetTextWidth(rText) * nMMPerLogical };
}

/** Font metrics of one run in whole device pixels of a device with the given
    resolution, the way the mapper measures them for the decoration metrics. */
struct DevicePixels
{
    tools::Long ascent = 0;
    tools::Long descent = 0;
};

DevicePixels devicePixels(const vcl::Font& rFont, sal_Int32 nDPI)
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetReferenceDevice(nDPI, nDPI);
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
    vcl::Font aMMFont(rFont);
    aMMFont.SetFontSize(OutputDevice::LogicToLogic(rFont.GetFontSize(), MapMode(MapUnit::MapTwip),
                                                  MapMode(MapUnit::Map100thMM)));
    aDevice->SetFont(aMMFont);
    vcl::Font aPixelFont(aMMFont);
    aPixelFont.SetFontSize(aDevice->LogicToPixel(aMMFont.GetFontSize()));
    aDevice->SetMapMode(MapMode(MapUnit::MapPixel));
    aDevice->SetFont(aPixelFont);
    const FontMetric aMetric = aDevice->GetFontMetric();
    return { std::abs(aMetric.GetAscent()), std::abs(aMetric.GetDescent()) };
}

/** Thickness and offsets of the straight text decorations of one font, in
    millimetres, from the integer formulas of
    FontMetricData::ImplInitTextLineSize() for the given device resolution. */
struct ExpectedDecorations
{
    double lineHeight = 0.0;
    double boldLineHeight = 0.0;
    double doubleLineHeight = 0.0;
    /// Distance between the two lines of a double line, edge to edge.
    double doubleLineGap = 0.0;
    /// Distance of the top of the underline from the baseline.
    double underlinePos = 0.0;
};

ExpectedDecorations expectedDecorations(const vcl::Font& rFont, sal_Int32 nDPI)
{
    const double nPixelMM = 25.4 / double(nDPI);
    const DevicePixels aPixels = devicePixels(rFont, nDPI);
    tools::Long nDescent = aPixels.descent;
    if (nDescent <= 0)
    {
        nDescent = aPixels.ascent / 10;
        if (!nDescent)
            nDescent = 1;
    }
    // #i55341#: fonts whose descent is too large for their ascent use a third
    // of the ascent.
    if (3 * nDescent > aPixels.ascent)
        nDescent = aPixels.ascent / 3;
    const tools::Long nLineHeight = std::max<tools::Long>(((nDescent * 25) + 50) / 100, 1);
    tools::Long nBoldLineHeight = ((nDescent * 50) + 50) / 100;
    if (nBoldLineHeight == nLineHeight)
        ++nBoldLineHeight;
    const tools::Long nDoubleLineHeight = std::max<tools::Long>(((nDescent * 16) + 50) / 100, 1);
    // #117909#: the minimum distance of the two lines grows with the device
    // resolution.
    const tools::Long nDoubleLineGap
        = std::max<tools::Long>(nDoubleLineHeight, 1 + nDPI / 150);
    ExpectedDecorations aResult;
    aResult.lineHeight = nLineHeight * nPixelMM;
    aResult.boldLineHeight = nBoldLineHeight * nPixelMM;
    aResult.doubleLineHeight = nDoubleLineHeight * nPixelMM;
    aResult.doubleLineGap = nDoubleLineGap * nPixelMM;
    aResult.underlinePos = ((aPixels.descent / 2) + 1) * nPixelMM;
    return aResult;
}

/** Width and vertical offset of an emphasis mark in whole device pixels, from
    the integer formulas of vcl::font::EmphasisMark.  That class is private to
    vcl, so the test repeats the values it computes for the styles the mapper
    emits; the resolution enters through the visible pixel space. */
struct EmphasisMarkPixels
{
    tools::Long width = 0;
    tools::Long yOffset = 0;
};

EmphasisMarkPixels emphasisMarkPixels(FontEmphasisMark eEmphasis, tools::Long nHeight,
                                      sal_Int32 nDPIY)
{
    EmphasisMarkPixels aResult;
    if (!nHeight)
        return aResult;
    tools::Long nDotSize = 0;
    switch (eEmphasis & FontEmphasisMark::Style)
    {
        case FontEmphasisMark::Dot:
            // A dot has 55% of the emphasis height.
            nDotSize = std::max<tools::Long>((nHeight * 550) / 1000, 1);
            aResult.width = nDotSize;
            aResult.yOffset = ((nHeight * 250) / 1000) / 2; // centre to the marks
            break;
        case FontEmphasisMark::Circle:
        case FontEmphasisMark::Disc:
            // Circle and disc have 80% of the emphasis height.
            nDotSize = std::max<tools::Long>((nHeight * 800) / 1000, 1);
            aResult.width = nDotSize;
            break;
        default:
            // Accent and NONE are not emitted by the mapper.
            return aResult;
    }
    // One visible pixel of space between the text and the mark.
    const tools::Long nOffY = 1 + (nDPIY / 300);
    if (nHeight - nDotSize >= 2 * nOffY)
        aResult.yOffset += nOffY;
    if (!(eEmphasis & FontEmphasisMark::PosBelow))
        aResult.yOffset += nDotSize;
    return aResult;
}

/// Centre line of one straight decoration path.
double lineCentre(const std::string& rPath)
{
    const std::vector<double> aBox = boundary(rPath);
    return aBox[1] + aBox[3] / 2.0;
}

/// Fonts whose fill colour is the character background of the run, the way
/// EditEngine records it for Calc and Impress.
vcl::Font backgroundFont(const ::Color& rColor)
{
    vcl::Font aFont(decorationFont());
    aFont.SetFillColor(rColor);
    aFont.SetTransparent(false);
    return aFont;
}

class DecorationTest : public test::BootstrapFixture
{
public:
    void testSingleUnderline();
    void testUnderlineFollowsAdvances();
    void testDoubleUnderline();
    void testDoubleUnderlineGapOfSmallFontsAtRecordingDpi();
    void testStraightDecorationsAtRecordingDpi();
    void testDefaultResolutionKeepsLegacyMetrics();
    void testLowResolutionUsesDevicePixelMetrics();
    void testDottedUnderline();
    void testDashedUnderline();
    void testMoreDashStyles();
    void testWaveUnderline();
    void testStrikeoutAndOverline();
    void testDecorationColors();
    void testTextLineAction();
    void testWordLineMode();
    void testEmphasisMarkKeepsTextSelectable();
    void testEmphasisMarkBelow();
    void testShadow();
    void testRelief();
    void testTextBackground();
    void testFontFillColorBackground();
    void testTextBackgroundReset();
    void testModuleBackgroundIsNotDuplicated();
    void testTextBackgroundEmphasisArea();
    void testRotatedTextBackground();
    void testRotatedDecoration();
    void testRotatedTextPlacement();
    void testOutlineTextLines();
    void testOutlineEmphasisMark();
    void testOutlineTextBackground();
    void testOutlineShadow();
    void testVerticalUnderlineAbove();
    void testDecorationColorFallbacks();
    void testSurrogatePairWordLineAndEmphasis();
    void testShadowFollowsStretchedAdvances();
    void testReliefFollowsExplicitAdvances();
    void testSmallFontDoubleWaveAtRecordingDpi();
    void testDiscEmphasisMarkAndUnderlineAtRecordingDpi();
    void testOutlineUnderlineAtQuarterTurn();

    CPPUNIT_TEST_SUITE(DecorationTest);
    CPPUNIT_TEST(testSingleUnderline);
    CPPUNIT_TEST(testUnderlineFollowsAdvances);
    CPPUNIT_TEST(testDoubleUnderline);
    CPPUNIT_TEST(testDoubleUnderlineGapOfSmallFontsAtRecordingDpi);
    CPPUNIT_TEST(testStraightDecorationsAtRecordingDpi);
    CPPUNIT_TEST(testDefaultResolutionKeepsLegacyMetrics);
    CPPUNIT_TEST(testLowResolutionUsesDevicePixelMetrics);
    CPPUNIT_TEST(testDottedUnderline);
    CPPUNIT_TEST(testDashedUnderline);
    CPPUNIT_TEST(testMoreDashStyles);
    CPPUNIT_TEST(testWaveUnderline);
    CPPUNIT_TEST(testStrikeoutAndOverline);
    CPPUNIT_TEST(testDecorationColors);
    CPPUNIT_TEST(testTextLineAction);
    CPPUNIT_TEST(testWordLineMode);
    CPPUNIT_TEST(testEmphasisMarkKeepsTextSelectable);
    CPPUNIT_TEST(testEmphasisMarkBelow);
    CPPUNIT_TEST(testShadow);
    CPPUNIT_TEST(testRelief);
    CPPUNIT_TEST(testTextBackground);
    CPPUNIT_TEST(testFontFillColorBackground);
    CPPUNIT_TEST(testTextBackgroundReset);
    CPPUNIT_TEST(testModuleBackgroundIsNotDuplicated);
    CPPUNIT_TEST(testTextBackgroundEmphasisArea);
    CPPUNIT_TEST(testRotatedTextBackground);
    CPPUNIT_TEST(testRotatedDecoration);
    CPPUNIT_TEST(testRotatedTextPlacement);
    CPPUNIT_TEST(testOutlineTextLines);
    CPPUNIT_TEST(testOutlineEmphasisMark);
    CPPUNIT_TEST(testOutlineTextBackground);
    CPPUNIT_TEST(testOutlineShadow);
    CPPUNIT_TEST(testVerticalUnderlineAbove);
    CPPUNIT_TEST(testDecorationColorFallbacks);
    CPPUNIT_TEST(testSurrogatePairWordLineAndEmphasis);
    CPPUNIT_TEST(testShadowFollowsStretchedAdvances);
    CPPUNIT_TEST(testReliefFollowsExplicitAdvances);
    CPPUNIT_TEST(testSmallFontDoubleWaveAtRecordingDpi);
    CPPUNIT_TEST(testDiscEmphasisMarkAndUnderlineAtRecordingDpi);
    CPPUNIT_TEST(testOutlineUnderlineAtQuarterTurn);
    CPPUNIT_TEST_SUITE_END();
};

void DecorationTest::testSingleUnderline()
{
    vcl::Font aFont(decorationFont());
    aFont.SetUnderline(LINESTYLE_SINGLE);
    const std::string aContent = exportPage(textPage(aFont, u"Underline"_ustr, {}));
    CPPUNIT_ASSERT(!aContent.empty());

    // The run stays one selectable text object, the underline is a path.
    const std::vector<std::string> aTexts = objectsOfKind(aContent, "TextObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aTexts.size());
    CPPUNIT_ASSERT(aTexts.front().find("Underline") != std::string::npos);
    CPPUNIT_ASSERT(aTexts.front().find("Fill=\"true\"") != std::string::npos);

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aPaths.size());
    CPPUNIT_ASSERT_EQUAL(std::string("false"), attribute(aPaths.front(), "Fill"));
    CPPUNIT_ASSERT_EQUAL(std::string("true"), attribute(aPaths.front(), "Stroke"));

    // A single line is one subpath: one move and one line command.
    CPPUNIT_ASSERT_EQUAL(size_t(1), countCommands(aPaths.front(), 'M'));
    CPPUNIT_ASSERT_EQUAL(size_t(1), countCommands(aPaths.front(), 'L'));

    // The line sits below the baseline (17.64 mm) and above the bottom of the
    // 14 pt text box (about 22.6 mm).
    const std::vector<double> aBox = boundary(aPaths.front());
    CPPUNIT_ASSERT_EQUAL(size_t(4), aBox.size());
    CPPUNIT_ASSERT_GREATER(17.64, aBox[1]);
    CPPUNIT_ASSERT_LESS(22.6, aBox[1]);
    // A "Liberation Sans" 14 pt "Underline" is about 22 mm wide.
    CPPUNIT_ASSERT_GREATER(15.0, aBox[2]);
    CPPUNIT_ASSERT_LESS(30.0, aBox[2]);

    const double nLineWidth = std::stod(attribute(aPaths.front(), "LineWidth"));
    CPPUNIT_ASSERT_GREATER(0.01, nLineWidth);
    CPPUNIT_ASSERT_LESS(0.6, nLineWidth);
}

void DecorationTest::testUnderlineFollowsAdvances()
{
    // Two characters with a recorded cumulative DX array of 500 and 1000 twips
    // are 17.64 mm wide, not the natural width of the glyphs.
    vcl::Font aFont(decorationFont());
    aFont.SetUnderline(LINESTYLE_SINGLE);
    const std::string aContent
        = exportPage(textPage(aFont, u"AB"_ustr, { 500, 1000 }));
    CPPUNIT_ASSERT(!aContent.empty());

    // The boundary grows by half the line width plus the stroke margin on both
    // sides, so the advance of the run is the width minus that margin.
    const std::vector<double> aBox = lineBoundary(aContent);
    CPPUNIT_ASSERT_EQUAL(size_t(4), aBox.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(17.64, aBox[2], 0.5);
}

void DecorationTest::testDoubleUnderline()
{
    vcl::Font aFont(decorationFont());
    aFont.SetUnderline(LINESTYLE_DOUBLE);
    const std::string aContent = exportPage(textPage(aFont, u"Double"_ustr, {}));
    CPPUNIT_ASSERT(!aContent.empty());

    // A double underline is two parallel lines, written as two paths.
    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(2), aPaths.size());
    CPPUNIT_ASSERT_EQUAL(size_t(1), countCommands(aPaths[0], 'M'));
    CPPUNIT_ASSERT_EQUAL(size_t(1), countCommands(aPaths[1], 'M'));
    CPPUNIT_ASSERT(attribute(aPaths[0], "DashPattern").empty());
    const std::vector<double> aFirst = boundary(aPaths[0]);
    const std::vector<double> aSecond = boundary(aPaths[1]);
    CPPUNIT_ASSERT_GREATER(0.2, std::abs(aFirst[1] - aSecond[1]));
}

void DecorationTest::testDoubleUnderlineGapOfSmallFontsAtRecordingDpi()
{
    // VCL keeps the two lines of a double underline at least 1 + DPIY/150 pixels
    // apart (#117909#).  On the 720 dpi reference device of the PDF export - the
    // device the OFD recording uses since W1 - that is five pixels, so a six
    // point double underline keeps 5 * 25.4/720 = 0.1764 mm between the lines.
    // The mapper used to assume one pixel of 1/300 inch for every resolution and
    // computed two such pixels, 0.169 mm, for the whole double line, which is
    // what merged the two lines of a small font.
    vcl::Font aFont(u"Liberation Sans"_ustr, Size(0, 120));
    aFont.SetUnderline(LINESTYLE_DOUBLE);
    const std::string aContent = exportPage(textPage(aFont, u"Six point"_ustr, {}), 720, 720);
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(2), aPaths.size());

    const ExpectedDecorations aExpected = expectedDecorations(aFont, 720);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(5.0 * 25.4 / 720.0, aExpected.doubleLineGap, 1e-6);
    for (const auto& rPath : aPaths)
    {
        CPPUNIT_ASSERT_EQUAL(std::string("Butt"), attribute(rPath, "Cap"));
        CPPUNIT_ASSERT_DOUBLES_EQUAL(aExpected.doubleLineHeight,
                                     std::stod(attribute(rPath, "LineWidth")), 0.001);
    }

    std::vector<double> aCentres{ lineCentre(aPaths[0]), lineCentre(aPaths[1]) };
    std::sort(aCentres.begin(), aCentres.end());
    // The lines are stroked on their centre, so the distance of the two centres
    // is the gap between them plus one line thickness.
    const double nGap = aCentres[1] - aCentres[0] - aExpected.doubleLineHeight;
    CPPUNIT_ASSERT_DOUBLES_EQUAL(aExpected.doubleLineGap, nGap, 0.005);
    // 0.1764 mm, the value the legacy 1/300 inch pixel could not produce.
    CPPUNIT_ASSERT_GREATER(0.176, nGap);
    // The two strokes stay apart instead of touching each other.
    CPPUNIT_ASSERT_GREATER(aExpected.doubleLineHeight, nGap);
}

void DecorationTest::testStraightDecorationsAtRecordingDpi()
{
    // A 14 pt run recorded on the 720 dpi device gets the thickness and the
    // offset of ImplInitTextLineSize() for that resolution: whole device pixels
    // of the recording device instead of one pixel of 1/300 inch.
    const vcl::Font aFont(decorationFont());
    const ExpectedDecorations aExpected = expectedDecorations(aFont, 720);
    CPPUNIT_ASSERT_GREATER(0.0, aExpected.lineHeight);
    // The bold line grew by a pixel instead of using the same thickness.
    CPPUNIT_ASSERT_GREATER(aExpected.lineHeight, aExpected.boldLineHeight);
    // A double line is thinner than a single one.
    CPPUNIT_ASSERT_LESS(aExpected.lineHeight, aExpected.doubleLineHeight);

    struct Style
    {
        FontLineStyle style;
        bool bold;
    };
    const Style aStyles[] = { { LINESTYLE_SINGLE, false },
                              { LINESTYLE_BOLD, true },
                              { LINESTYLE_DOTTED, false } };
    for (const auto& rStyle : aStyles)
    {
        vcl::Font aStyled(aFont);
        aStyled.SetUnderline(rStyle.style);
        const std::string aContent = exportPage(textPage(aStyled, u"Single"_ustr, {}), 720, 720);
        CPPUNIT_ASSERT(!aContent.empty());

        const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
        CPPUNIT_ASSERT_EQUAL(size_t(1), aPaths.size());
        const double nThickness = std::stod(attribute(aPaths.front(), "LineWidth"));
        const double nExpected = rStyle.bold ? aExpected.boldLineHeight : aExpected.lineHeight;
        CPPUNIT_ASSERT_DOUBLES_EQUAL(nExpected, nThickness, 0.001);
        // VCL fills a rectangle below the underline offset, OFD strokes the line
        // on the centre of that rectangle - the position the PDF export uses.
        const double nBaselineMM = double(constBaseline) / 1440.0 * 25.4;
        CPPUNIT_ASSERT_DOUBLES_EQUAL(nBaselineMM + aExpected.underlinePos,
                                     lineCentre(aPaths.front()), 0.005);
        // The decoration stays below the baseline of the run.
        CPPUNIT_ASSERT_GREATER(nBaselineMM, lineCentre(aPaths.front()));
        if (rStyle.style == LINESTYLE_DOTTED)
        {
            // A dot is as long as the line is thick.
            const std::vector<double> aDashes = numbers(attribute(aPaths.front(), "DashPattern"));
            CPPUNIT_ASSERT_EQUAL(size_t(2), aDashes.size());
            CPPUNIT_ASSERT_DOUBLES_EQUAL(nThickness, aDashes[0], 0.001);
        }
    }

    // The double line uses the thinner thickness and keeps the distance VCL
    // leaves free between the two lines.
    vcl::Font aDouble(aFont);
    aDouble.SetUnderline(LINESTYLE_DOUBLE);
    const std::vector<std::string> aDoublePaths
        = objectsOfKind(exportPage(textPage(aDouble, u"Double"_ustr, {}), 720, 720), "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(2), aDoublePaths.size());
    for (const auto& rPath : aDoublePaths)
    {
        CPPUNIT_ASSERT_DOUBLES_EQUAL(aExpected.doubleLineHeight,
                                     std::stod(attribute(rPath, "LineWidth")), 0.001);
        // Both lines stay between the baseline and the descent of the run.
        CPPUNIT_ASSERT_GREATER(double(constBaseline) / 1440.0 * 25.4, lineCentre(rPath));
    }
    std::vector<double> aDoubleCentres{ lineCentre(aDoublePaths[0]), lineCentre(aDoublePaths[1]) };
    std::sort(aDoubleCentres.begin(), aDoubleCentres.end());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(
        aExpected.doubleLineGap,
        aDoubleCentres[1] - aDoubleCentres[0] - aExpected.doubleLineHeight, 0.005);
}

void DecorationTest::testDefaultResolutionKeepsLegacyMetrics()
{
    // Without a known recording resolution the mapper keeps the historical
    // millimetre formulas with a 1/300 inch pixel, so pages that are only
    // replayed and the existing expectations do not drift.
    constexpr double nPixel = 25.4 / 300.0;
    vcl::Font aFont(decorationFont());
    aFont.SetUnderline(LINESTYLE_DOUBLE);
    const std::string aContent = exportPage(textPage(aFont, u"Double"_ustr, {}));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(2), aPaths.size());

    const MappedTextMetrics aMetrics = mappedTextMetrics(aFont, u"Double"_ustr);
    const double nDoubleLineHeight = std::max(aMetrics.descent * 0.16, nPixel);
    const double nDoubleLineGap = std::max(nDoubleLineHeight, 2.0 * nPixel);
    for (const auto& rPath : aPaths)
        CPPUNIT_ASSERT_DOUBLES_EQUAL(nDoubleLineHeight,
                                     std::stod(attribute(rPath, "LineWidth")), 0.001);

    std::vector<double> aCentres{ lineCentre(aPaths[0]), lineCentre(aPaths[1]) };
    std::sort(aCentres.begin(), aCentres.end());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(nDoubleLineGap + nDoubleLineHeight,
                                 aCentres[1] - aCentres[0], 0.005);

    vcl::Font aSingle(aFont);
    aSingle.SetUnderline(LINESTYLE_SINGLE);
    const std::string aSingleContent = exportPage(textPage(aSingle, u"Single"_ustr, {}));
    const std::vector<std::string> aSinglePaths = objectsOfKind(aSingleContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aSinglePaths.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(std::max(aMetrics.descent * 0.25, nPixel),
                                 std::stod(attribute(aSinglePaths.front(), "LineWidth")),
                                 0.001);

    // The explicit 300 dpi path - the resolution the historical formulas
    // assumed - stays within one device pixel of the legacy values.
    const std::string aContent300 = exportPage(textPage(aFont, u"Double"_ustr, {}), 300, 300);
    const std::vector<std::string> aPaths300 = objectsOfKind(aContent300, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(2), aPaths300.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(nDoubleLineHeight,
                                 std::stod(attribute(aPaths300.front(), "LineWidth")), nPixel);
    std::vector<double> aCentres300{ lineCentre(aPaths300[0]), lineCentre(aPaths300[1]) };
    std::sort(aCentres300.begin(), aCentres300.end());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(aCentres[1] - aCentres[0], aCentres300[1] - aCentres300[0],
                                 2.0 * nPixel);
}

void DecorationTest::testLowResolutionUsesDevicePixelMetrics()
{
    // A 96 dpi device has a minimum double line distance of 1 + 96/150 = 1 pixel,
    // i.e. 0.265 mm: the metrics follow the device instead of the fixed 1/300
    // inch pixel, which kept 0.169 mm.
    const vcl::Font aFont(decorationFont());
    vcl::Font aDouble(aFont);
    aDouble.SetUnderline(LINESTYLE_DOUBLE);
    const std::string aContent = exportPage(textPage(aDouble, u"Double"_ustr, {}), 96, 96);
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(2), aPaths.size());
    const ExpectedDecorations aExpected = expectedDecorations(aDouble, 96);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(25.4 / 96.0, aExpected.doubleLineGap, 1e-6);
    for (const auto& rPath : aPaths)
        CPPUNIT_ASSERT_DOUBLES_EQUAL(aExpected.doubleLineHeight,
                                     std::stod(attribute(rPath, "LineWidth")), 0.001);

    std::vector<double> aCentres{ lineCentre(aPaths[0]), lineCentre(aPaths[1]) };
    std::sort(aCentres.begin(), aCentres.end());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(aExpected.doubleLineGap,
                                 aCentres[1] - aCentres[0] - aExpected.doubleLineHeight, 0.005);
}

void DecorationTest::testDottedUnderline()
{
    vcl::Font aFont(decorationFont());
    aFont.SetUnderline(LINESTYLE_DOTTED);
    const std::string aContent = exportPage(textPage(aFont, u"Dotted"_ustr, {}));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aPaths.size());
    const std::string aPattern = attribute(aPaths.front(), "DashPattern");
    CPPUNIT_ASSERT(!aPattern.empty());
    const std::vector<double> aDashes = numbers(aPattern);
    CPPUNIT_ASSERT_EQUAL(size_t(2), aDashes.size());
    // A dot of a dotted line is as long as the line is thick.
    const double nLineWidth = std::stod(attribute(aPaths.front(), "LineWidth"));
    CPPUNIT_ASSERT_DOUBLES_EQUAL(nLineWidth, aDashes[0], 0.001);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(nLineWidth, aDashes[1], 0.001);
    CPPUNIT_ASSERT_EQUAL(std::string("Butt"), attribute(aPaths.front(), "Cap"));
}

void DecorationTest::testDashedUnderline()
{
    vcl::Font aFont(decorationFont());
    aFont.SetUnderline(LINESTYLE_DASH);
    const std::string aContent = exportPage(textPage(aFont, u"Dashed"_ustr, {}));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aPaths.size());
    const std::vector<double> aDashes = numbers(attribute(aPaths.front(), "DashPattern"));
    CPPUNIT_ASSERT_EQUAL(size_t(2), aDashes.size());
    // VCL draws a 1 mm dash with a 0.5 mm gap for the short dash style; the
    // dash grows with the line thickness (four times the line width).
    const double nLineWidth = std::stod(attribute(aPaths.front(), "LineWidth"));
    CPPUNIT_ASSERT_DOUBLES_EQUAL(std::max(1.0, 4.0 * nLineWidth), aDashes[0], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(std::max(0.5, 1.5 * nLineWidth), aDashes[1], 0.01);
}

void DecorationTest::testMoreDashStyles()
{
    // The remaining VCL line styles: long dash (2 mm / 1 mm), dash dot and
    // double dash dot, whose segment counts follow ImplDrawStraightTextLine().
    // Style, number of DashPattern entries and the index of the long dash.
    struct Style
    {
        FontLineStyle style;
        size_t entries;
        size_t dash;
    };
    const Style aStyles[] = { { LINESTYLE_LONGDASH, 2, 0 },
                              { LINESTYLE_DASHDOT, 4, 2 },
                              { LINESTYLE_DASHDOTDOT, 6, 4 } };
    for (const auto& rStyle : aStyles)
    {
        const FontLineStyle eStyle = rStyle.style;
        vcl::Font aFont(decorationFont());
        aFont.SetUnderline(eStyle);
        const std::string aContent = exportPage(textPage(aFont, u"Dashes"_ustr, {}));
        CPPUNIT_ASSERT(!aContent.empty());

        const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
        CPPUNIT_ASSERT_EQUAL(size_t(1), aPaths.size());
        const std::vector<double> aDashes = numbers(attribute(aPaths.front(), "DashPattern"));
        CPPUNIT_ASSERT_EQUAL(rStyle.entries, aDashes.size());
        const double nLineWidth = std::stod(attribute(aPaths.front(), "LineWidth"));
        if (eStyle == LINESTYLE_LONGDASH)
        {
            CPPUNIT_ASSERT_DOUBLES_EQUAL(std::max(2.0, 6.0 * nLineWidth), aDashes[0], 0.01);
            CPPUNIT_ASSERT_DOUBLES_EQUAL(std::max(1.0, 2.0 * nLineWidth), aDashes[1], 0.01);
        }
        else
        {
            // The dash of the dash dot styles is the long one, the dots are as
            // long as the line is thick.
            CPPUNIT_ASSERT_DOUBLES_EQUAL(std::max(1.0, 4.0 * nLineWidth),
                                         aDashes[rStyle.dash], 0.01);
            CPPUNIT_ASSERT_DOUBLES_EQUAL(nLineWidth, aDashes[0], 0.01);
        }
    }
}

void DecorationTest::testWaveUnderline()
{
    vcl::Font aFont(decorationFont());
    aFont.SetUnderline(LINESTYLE_WAVE);
    const std::string aContent = exportPage(textPage(aFont, u"Wave wave"_ustr, {}));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aPaths.size());
    // The wave is a polyline instead of a dash pattern.
    CPPUNIT_ASSERT(attribute(aPaths.front(), "DashPattern").empty());
    CPPUNIT_ASSERT_GREATER(size_t(8), countCommands(aPaths.front(), 'L'));

    const std::vector<double> aBox = boundary(aPaths.front());
    CPPUNIT_ASSERT_EQUAL(size_t(4), aBox.size());
    // The wave has a height of about half the descent, i.e. clearly more than
    // the hair line of a straight underline.
    CPPUNIT_ASSERT_GREATER(0.3, aBox[3]);
}

void DecorationTest::testStrikeoutAndOverline()
{
    vcl::Font aFont(decorationFont());
    aFont.SetStrikeout(STRIKEOUT_SINGLE);
    aFont.SetOverline(LINESTYLE_SINGLE);
    const std::string aContent = exportPage(textPage(aFont, u"Strike"_ustr, {}));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(2), aPaths.size());

    const double nBaseline = double(constBaseline) / 1440.0 * 25.4;
    std::vector<double> aOverline = boundary(aPaths[0]);
    std::vector<double> aStrikeout = boundary(aPaths[1]);
    if (aStrikeout[1] < aOverline[1])
        std::swap(aOverline, aStrikeout);
    // The overline sits above the text, the strikeout crosses it above the
    // baseline (VCL places it at a third of the ascent).
    CPPUNIT_ASSERT_LESS(aStrikeout[1], aOverline[1] + aOverline[3]);
    CPPUNIT_ASSERT_LESS(nBaseline, aStrikeout[1]);
    CPPUNIT_ASSERT_GREATER(0.2, nBaseline - aStrikeout[1]);
}

void DecorationTest::testDecorationColors()
{
    vcl::Font aFont(decorationFont());
    aFont.SetUnderline(LINESTYLE_SINGLE);
    aFont.SetOverline(LINESTYLE_SINGLE);
    aFont.SetStrikeout(STRIKEOUT_SINGLE);
    const std::string aContent = exportPage(textPage(
        aFont, u"Colors"_ustr, {}, [](VirtualDevice& rDevice) {
            rDevice.SetTextColor(aGreen);
            rDevice.SetTextLineColor(aRed);
            rDevice.SetOverlineColor(aBlue);
        }));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(3), aPaths.size());
    const double nBaseline = double(constBaseline) / 1440.0 * 25.4;
    // Sort the three lines from the top of the page: overline, strikeout and
    // underline (the underline is the only one below the baseline).
    std::vector<std::pair<double, std::vector<double>>> aLines;
    for (const auto& rPath : aPaths)
    {
        std::vector<double> aColor = colorAttribute(rPath, "StrokeColor");
        CPPUNIT_ASSERT_EQUAL(size_t(3), aColor.size());
        aLines.emplace_back(boundary(rPath)[1], std::move(aColor));
    }
    std::sort(aLines.begin(), aLines.end(),
              [](const auto& rLeft, const auto& rRight) { return rLeft.first < rRight.first; });
    CPPUNIT_ASSERT_EQUAL(size_t(3), aLines.size());

    // The overline uses the overline colour (blue).
    CPPUNIT_ASSERT_GREATER(200.0, aLines[0].second[2]);
    CPPUNIT_ASSERT_LESS(60.0, aLines[0].second[0]);
    // The strikeout always uses the text colour (green).
    CPPUNIT_ASSERT_GREATER(150.0, aLines[1].second[1]);
    CPPUNIT_ASSERT_LESS(60.0, aLines[1].second[0]);
    // The underline uses the text line colour (red).
    CPPUNIT_ASSERT_GREATER(200.0, aLines[2].second[0]);
    CPPUNIT_ASSERT_LESS(60.0, aLines[2].second[1]);
    CPPUNIT_ASSERT_GREATER(nBaseline, aLines[2].first);
}

void DecorationTest::testTextLineAction()
{
    // OutputDevice::DrawTextLine() records the decoration itself; the mapper
    // must turn the action into the same geometry as the font attributes.
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(1200, 1200));

    GDIMetaFile aPage;
    aPage.Record(aDevice.get());
    aDevice->Push();
    aDevice->SetMapMode(MapMode(MapUnit::MapTwip));
    aDevice->SetFont(decorationFont());
    aDevice->DrawTextLine(Point(constBaseline, constBaseline), 3000, STRIKEOUT_NONE,
                          LINESTYLE_SINGLE, LINESTYLE_NONE);
    aDevice->Pop();
    aPage.Stop();

    const std::string aContent = exportPage(aPage);
    CPPUNIT_ASSERT(!aContent.empty());

    // No text was drawn, only the decoration line.
    CPPUNIT_ASSERT(objectsOfKind(aContent, "TextObject").empty());
    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aPaths.size());
    CPPUNIT_ASSERT_EQUAL(size_t(1), countCommands(aPaths.front(), 'M'));
    const std::vector<double> aBox = boundary(aPaths.front());
    // 3000 twips are 52.9 mm; the boundary also covers half the stroke width.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(52.9, aBox[2], 0.6);
    CPPUNIT_ASSERT_GREATER(17.64, aBox[1]);
}

void DecorationTest::testWordLineMode()
{
    // "AB CD" with 500 twips per character: the underline covers the two words
    // only, so VCL's word line mode becomes two subpaths.
    vcl::Font aFont(decorationFont());
    aFont.SetUnderline(LINESTYLE_SINGLE);
    aFont.SetWordLineMode(true);
    const std::string aContent
        = exportPage(textPage(aFont, u"AB CD"_ustr, { 500, 1000, 1500, 2000, 2500 }));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aPaths.size());
    CPPUNIT_ASSERT_EQUAL(size_t(2), countCommands(aPaths.front(), 'M'));
    CPPUNIT_ASSERT_EQUAL(size_t(2), countCommands(aPaths.front(), 'L'));

    // The two sub paths skip the space but the boundary of the object still
    // covers the whole run: 2500 twips are 44.1 mm.
    const std::vector<double> aBox = boundary(aPaths.front());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(44.1, aBox[2], 0.6);
}

void DecorationTest::testEmphasisMarkKeepsTextSelectable()
{
    vcl::Font aFont(decorationFont());
    aFont.SetEmphasisMark(FontEmphasisMark::Dot);
    const std::string aContent = exportPage(textPage(aFont, u"Emphasis"_ustr, {}));
    CPPUNIT_ASSERT(!aContent.empty());

    // The text stays one selectable object; the marks are filled paths.
    const std::vector<std::string> aTexts = objectsOfKind(aContent, "TextObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aTexts.size());
    CPPUNIT_ASSERT(aTexts.front().find("Emphasis") != std::string::npos);

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aPaths.size());
    CPPUNIT_ASSERT_EQUAL(std::string("true"), attribute(aPaths.front(), "Fill"));
    CPPUNIT_ASSERT_EQUAL(std::string("false"), attribute(aPaths.front(), "Stroke"));
    // One mark per character, each an ellipse.
    CPPUNIT_ASSERT_EQUAL(size_t(8), countCommands(aPaths.front(), 'M'));
    const std::vector<double> aBox = boundary(aPaths.front());
    // The marks sit above the baseline.
    CPPUNIT_ASSERT_LESS(double(constBaseline) / 1440.0 * 25.4, aBox[1] + aBox[3]);
}

void DecorationTest::testEmphasisMarkBelow()
{
    vcl::Font aFont(decorationFont());
    aFont.SetEmphasisMark(FontEmphasisMark::Disc | FontEmphasisMark::PosBelow);
    const std::string aContent = exportPage(textPage(aFont, u"Below"_ustr, {}));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aTexts = objectsOfKind(aContent, "TextObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aTexts.size());
    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aPaths.size());
    CPPUNIT_ASSERT_EQUAL(std::string("true"), attribute(aPaths.front(), "Fill"));
    // The mark of PosBelow is placed below the baseline, inside the descent.
    const std::vector<double> aBox = boundary(aPaths.front());
    const double nBaseline = double(constBaseline) / 1440.0 * 25.4;
    CPPUNIT_ASSERT_GREATER(nBaseline, aBox[1]);
}

void DecorationTest::testShadow()
{
    vcl::Font aFont(decorationFont());
    aFont.SetShadow(true);
    const std::string aContent = exportPage(textPage(aFont, u"Shadow"_ustr, {}));
    CPPUNIT_ASSERT(!aContent.empty());

    // Text remains selectable, the shadow copy is a filled glyph outline.
    const std::vector<std::string> aTexts = objectsOfKind(aContent, "TextObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aTexts.size());
    CPPUNIT_ASSERT(aTexts.front().find("Shadow") != std::string::npos);

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aPaths.size());
    CPPUNIT_ASSERT_EQUAL(std::string("true"), attribute(aPaths.front(), "Fill"));
    CPPUNIT_ASSERT_EQUAL(std::string("false"), attribute(aPaths.front(), "Stroke"));

    // The shadow is drawn below and to the right of the text: its boundary
    // starts right of the text origin.
    const std::vector<double> aTextBox = boundary(aTexts.front());
    const std::vector<double> aShadowBox = boundary(aPaths.front());
    CPPUNIT_ASSERT_GREATER(aTextBox[0], aShadowBox[0]);
    CPPUNIT_ASSERT_GREATER(aTextBox[1], aShadowBox[1]);
}

void DecorationTest::testRelief()
{
    vcl::Font aFont(decorationFont());
    aFont.SetRelief(FontRelief::Embossed);
    const std::string aContent = exportPage(textPage(aFont, u"Relief"_ustr, {}));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aTexts = objectsOfKind(aContent, "TextObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aTexts.size());
    // VCL draws black relief text white; the offset copy provides the contrast.
    const std::vector<double> aFill = colorAttribute(aTexts.front(), "FillColor");
    CPPUNIT_ASSERT_EQUAL(size_t(3), aFill.size());
    CPPUNIT_ASSERT_GREATER(250.0, aFill[0]);
    CPPUNIT_ASSERT_GREATER(250.0, aFill[1]);
    CPPUNIT_ASSERT_GREATER(250.0, aFill[2]);

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aPaths.size());
    CPPUNIT_ASSERT_EQUAL(std::string("true"), attribute(aPaths.front(), "Fill"));
}

void DecorationTest::testTextBackground()
{
    const std::string aContent = exportPage(textPage(
        decorationFont(), u"Background"_ustr, {}, [](VirtualDevice& rDevice) {
            rDevice.SetTextFillColor(COL_YELLOW);
        }));
    CPPUNIT_ASSERT(!aContent.empty());

    // The background is a filled rectangle painted before the text.
    const size_t nPath = aContent.find("<ofd:PathObject");
    const size_t nText = aContent.find("<ofd:TextObject");
    CPPUNIT_ASSERT(nPath != std::string::npos);
    CPPUNIT_ASSERT(nText != std::string::npos);
    CPPUNIT_ASSERT_LESS(nText, nPath);

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aPaths.size());
    CPPUNIT_ASSERT_EQUAL(std::string("true"), attribute(aPaths.front(), "Fill"));
    CPPUNIT_ASSERT_EQUAL(std::string("false"), attribute(aPaths.front(), "Stroke"));
    const std::vector<double> aBox = boundary(aPaths.front());
    // The box starts above the baseline and covers the whole run.
    CPPUNIT_ASSERT_LESS(double(constBaseline) / 1440.0 * 25.4, aBox[1]);
    CPPUNIT_ASSERT_GREATER(15.0, aBox[2]);
}

void DecorationTest::testFontFillColorBackground()
{
    // Calc and Impress record the character background as the fill colour of
    // the font (EditEngine keeps EE_CHAR_BKGCOLOR in vcl::Font::GetFillColor()),
    // so the metafile has no TEXTFILLCOLOR action at all.  VCL fills the box in
    // ImplDrawTextBackground() without recording it, so the mapper has to
    // create the background from the FONT action alone.
    const vcl::Font aFont = backgroundFont(aRed);
    const OUString aText(u"Background"_ustr);
    const std::string aContent = exportPage(textPage(aFont, aText, {}));
    CPPUNIT_ASSERT(!aContent.empty());

    CPPUNIT_ASSERT_EQUAL(size_t(1), objectsOfKind(aContent, "TextObject").size());
    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aPaths.size());
    CPPUNIT_ASSERT_EQUAL(std::string("true"), attribute(aPaths.front(), "Fill"));
    CPPUNIT_ASSERT_EQUAL(std::string("false"), attribute(aPaths.front(), "Stroke"));
    const std::vector<double> aFill = colorAttribute(aPaths.front(), "FillColor");
    CPPUNIT_ASSERT_EQUAL(size_t(3), aFill.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(255.0, aFill[0], 0.5);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aFill[1], 0.5);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aFill[2], 0.5);

    // VCL fills from the ascent down to the descent, starting at the baseline
    // of the run and spanning its whole advance width.
    const MappedTextMetrics aMetrics = mappedTextMetrics(aFont, aText);
    const double nBaseline = double(constBaseline) / 1440.0 * 25.4;
    const std::vector<double> aBox = boundary(aPaths.front());
    CPPUNIT_ASSERT_EQUAL(size_t(4), aBox.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(nBaseline, aBox[0], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(nBaseline - aMetrics.ascent, aBox[1], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(aMetrics.width, aBox[2], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(aMetrics.ascent + aMetrics.descent, aBox[3], 0.01);

    // One rectangle, and it is painted before the text.
    CPPUNIT_ASSERT_EQUAL(size_t(1), countCommands(aPaths.front(), 'M'));
    CPPUNIT_ASSERT_LESS(aContent.find("<ofd:TextObject"), aContent.find("<ofd:PathObject"));
}

void DecorationTest::testTextBackgroundReset()
{
    // OutputDevice::SetTextFillColor() without an argument records a
    // TEXTFILLCOLOR action that only clears the background again.
    const std::string aContent = exportPage(textPage(
        decorationFont(), u"Reset"_ustr, {}, [](VirtualDevice& rDevice) {
            rDevice.SetTextFillColor(aGreen);
            rDevice.SetTextFillColor();
        }));
    CPPUNIT_ASSERT(!aContent.empty());
    CPPUNIT_ASSERT_EQUAL(size_t(1), objectsOfKind(aContent, "TextObject").size());
    CPPUNIT_ASSERT(objectsOfKind(aContent, "PathObject").empty());
}

void DecorationTest::testModuleBackgroundIsNotDuplicated()
{
    // Writer draws the character highlight and the character shading itself
    // (SwTextPaintInfo::DrawBackBrush()) and records the font with a
    // transparent fill colour; the mapper has to keep the rectangle of the
    // module and must not add a second background from the font state.
    const tools::Rectangle aRect(Point(constBaseline, constBaseline - 50), Size(2000, 400));
    const std::string aContent
        = exportPage(textPage(decorationFont(), u"Highlighted"_ustr, {},
                              [&aRect](VirtualDevice& rDevice) {
                                  rDevice.SetFillColor(COL_YELLOW);
                                  rDevice.SetLineColor();
                                  rDevice.DrawRect(aRect);
                              }));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aPaths.size());
    const std::vector<double> aFill = colorAttribute(aPaths.front(), "FillColor");
    CPPUNIT_ASSERT_EQUAL(size_t(3), aFill.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(255.0, aFill[0], 0.5);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(255.0, aFill[1], 0.5);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aFill[2], 0.5);

    // The open geometry is the rectangle the module recorded, not the
    // ascent to descent box of the mapper.
    constexpr double nFromTwip = 25.4 / 1440.0;
    const std::vector<double> aBox = boundary(aPaths.front());
    CPPUNIT_ASSERT_EQUAL(size_t(4), aBox.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(constBaseline * nFromTwip, aBox[0], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL((constBaseline - 50) * nFromTwip, aBox[1], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(2000 * nFromTwip, aBox[2], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(400 * nFromTwip, aBox[3], 0.01);
}

void DecorationTest::testTextBackgroundEmphasisArea()
{
    // VCL grows the background by the emphasis area: the box starts at
    // ascent + mnEmphasisAscent and its height is line height +
    // mnEmphasisAscent + mnEmphasisDescent, where the reserve is 25 % of the
    // line height (OutputDevice::ImplNewFont()).
    const vcl::Font aPlain = backgroundFont(aGreen);
    vcl::Font aMarked(aPlain);
    aMarked.SetEmphasisMark(FontEmphasisMark::Dot);

    auto backgroundHeight = [](const vcl::Font& rFont) {
        const std::string aContent = exportPage(textPage(rFont, u"Marked"_ustr, {}));
        const std::vector<double> aBox = filledRectBoundary(aContent);
        return aBox.size() == 4 ? aBox[3] : 0.0;
    };

    const double nPlain = backgroundHeight(aPlain);
    const double nMarked = backgroundHeight(aMarked);
    CPPUNIT_ASSERT_GREATER(1.0, nPlain);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(nPlain * 1.25, nMarked, 0.02 * nPlain);
}

void DecorationTest::testRotatedTextBackground()
{
    // The background is rotated with the run, so its box has the ascent to
    // descent extent across the advance direction.
    vcl::Font aFont = backgroundFont(aBlue);
    aFont.SetOrientation(900_deg10);
    const OUString aText(u"Rotated"_ustr);
    const std::string aContent = exportPage(textPage(aFont, aText, {}));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aPaths.size());
    CPPUNIT_ASSERT_EQUAL(std::string("true"), attribute(aPaths.front(), "Fill"));

    const MappedTextMetrics aMetrics = mappedTextMetrics(aFont, aText);
    const std::vector<double> aBox = boundary(aPaths.front());
    CPPUNIT_ASSERT_EQUAL(size_t(4), aBox.size());
    // Rotated by 90 degrees the box is as high as the advance and as wide as
    // the ascent to descent extent.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(aMetrics.ascent + aMetrics.descent, aBox[2], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(aMetrics.width, aBox[3], 0.01);
}

void DecorationTest::testRotatedDecoration()
{
    vcl::Font aFont(decorationFont());
    aFont.SetUnderline(LINESTYLE_SINGLE);
    aFont.SetOrientation(900_deg10); // 90 degrees
    const std::string aContent = exportPage(textPage(aFont, u"Rotated"_ustr, {}));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aPaths.size());
    const std::vector<double> aBox = boundary(aPaths.front());
    CPPUNIT_ASSERT_EQUAL(size_t(4), aBox.size());
    // Rotated by 90 degrees the line runs vertically: the height of its
    // boundary is the advance of the run and clearly larger than the width.
    CPPUNIT_ASSERT_GREATER(aBox[2], aBox[3]);
    CPPUNIT_ASSERT_GREATER(15.0, aBox[3]);
}

void DecorationTest::testRotatedTextPlacement()
{
    // A rotated run is placed by its Boundary plus the CTM
    // (page = Boundary.topLeft + CTM * local); readers clip the local geometry to
    // the Boundary, so the baseline of the run has to end up inside that box.
    vcl::Font aFont(decorationFont());
    aFont.SetUnderline(LINESTYLE_SINGLE);
    aFont.SetOrientation(900_deg10);
    const std::string aContent = exportPage(textPage(aFont, u"Rotated"_ustr, {}));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aTexts = objectsOfKind(aContent, "TextObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aTexts.size());
    const std::vector<double> aBox = boundary(aTexts.front());
    CPPUNIT_ASSERT_EQUAL(size_t(4), aBox.size());

    const std::vector<double> aCtm = numbers(attribute(aTexts.front(), "CTM"));
    CPPUNIT_ASSERT_EQUAL(size_t(6), aCtm.size());
    const size_t nCode = aTexts.front().find("<ofd:TextCode");
    CPPUNIT_ASSERT(nCode != std::string::npos);
    const std::string aCodeTag
        = aTexts.front().substr(nCode, aTexts.front().find('>', nCode) - nCode);
    const double nLocalX = std::stod(attribute(aCodeTag, "X"));
    const double nLocalY = std::stod(attribute(aCodeTag, "Y"));
    const double nPageX = aBox[0] + aCtm[0] * nLocalX + aCtm[2] * nLocalY;
    const double nPageY = aBox[1] + aCtm[1] * nLocalX + aCtm[3] * nLocalY;
    CPPUNIT_ASSERT_GREATER(aBox[0] - 0.01, nPageX);
    CPPUNIT_ASSERT_LESS(aBox[0] + aBox[2] + 0.01, nPageX);
    CPPUNIT_ASSERT_GREATER(aBox[1] - 0.01, nPageY);
    CPPUNIT_ASSERT_LESS(aBox[1] + aBox[3] + 0.01, nPageY);

    // The underline is page space geometry next to the text, so it has to be
    // inside the same area as the text object (rotated by 90 degrees it is a
    // vertical line as long as the run).
    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aPaths.size());
    const std::vector<double> aLine = boundary(aPaths.front());
    CPPUNIT_ASSERT_GREATER(aBox[0] - 1.0, aLine[0]);
    CPPUNIT_ASSERT_LESS(aBox[0] + aBox[2] + 1.0, aLine[0]);
    CPPUNIT_ASSERT_GREATER(aBox[1] - 1.0, aLine[1]);
    CPPUNIT_ASSERT_LESS(aBox[1] + aBox[3] + 1.0, aLine[1]);
    CPPUNIT_ASSERT_LESS(1.0, aLine[2]);
    CPPUNIT_ASSERT_GREATER(10.0, aLine[3]);
}

void DecorationTest::testOutlineTextLines()
{
    // Outlined text (Draw's "outline font") is emitted as glyph contours, but
    // VCL still draws its text lines: OutputDevice::ImplDrawTextDirect() calls
    // ImplDrawTextLines() after DrawText() for outline runs as well.
    vcl::Font aFont(decorationFont());
    aFont.SetOutline(true);
    aFont.SetUnderline(LINESTYLE_SINGLE);
    aFont.SetOverline(LINESTYLE_SINGLE);
    aFont.SetStrikeout(STRIKEOUT_SINGLE);
    const std::string aContent = exportPage(textPage(aFont, u"Outline"_ustr, {}));
    CPPUNIT_ASSERT(!aContent.empty());

    // The run is not selectable text any more, the glyphs are contours.
    CPPUNIT_ASSERT(objectsOfKind(aContent, "TextObject").empty());

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(4), aPaths.size());

    const double nBaseline = double(constBaseline) / 1440.0 * 25.4;
    size_t nUnderline = 0;
    size_t nOverline = 0;
    size_t nStrikeout = 0;
    size_t nGlyphs = 0;
    for (const auto& rPath : aPaths)
    {
        // Every object of the run is vector geometry: the contours are stroked
        // glyph outlines, the text lines are one straight sub path each.
        CPPUNIT_ASSERT_EQUAL(std::string("false"), attribute(rPath, "Fill"));
        CPPUNIT_ASSERT_EQUAL(std::string("true"), attribute(rPath, "Stroke"));
        if (countCommands(rPath, 'M') != 1 || countCommands(rPath, 'L') != 1)
        {
            ++nGlyphs;
            continue;
        }
        // The strikeout crosses the text just above the baseline, the overline
        // sits above the ascent.
        const std::vector<double> aBox = boundary(rPath);
        if (aBox[1] > nBaseline)
            ++nUnderline;
        else if (aBox[1] + aBox[3] < nBaseline - 2.5)
            ++nOverline;
        else
            ++nStrikeout;
    }
    CPPUNIT_ASSERT_EQUAL(size_t(1), nGlyphs);
    CPPUNIT_ASSERT_EQUAL(size_t(1), nUnderline);
    CPPUNIT_ASSERT_EQUAL(size_t(1), nOverline);
    CPPUNIT_ASSERT_EQUAL(size_t(1), nStrikeout);
}

void DecorationTest::testOutlineEmphasisMark()
{
    // VCL draws the emphasis marks of an outline run too
    // (ImplDrawTextDirect() calls ImplDrawEmphasisMarks() before the glyphs
    // become contours).
    vcl::Font aFont(decorationFont());
    aFont.SetOutline(true);
    aFont.SetEmphasisMark(FontEmphasisMark::Dot);
    const std::string aContent = exportPage(textPage(aFont, u"Marks"_ustr, {}));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(2), aPaths.size());
    CPPUNIT_ASSERT(objectsOfKind(aContent, "TextObject").empty());
    size_t nMarks = 0;
    for (const auto& rPath : aPaths)
    {
        if (attribute(rPath, "Fill") != "true")
            continue;
        ++nMarks;
        // One dot per character, all in one filled path.
        CPPUNIT_ASSERT_EQUAL(size_t(5), countCommands(rPath, 'M'));
        const std::vector<double> aBox = boundary(rPath);
        const double nBaseline = double(constBaseline) / 1440.0 * 25.4;
        CPPUNIT_ASSERT_LESS(nBaseline, aBox[1] + aBox[3]);
    }
    CPPUNIT_ASSERT_EQUAL(size_t(1), nMarks);
}

void DecorationTest::testOutlineTextBackground()
{
    // The text background of OutputDevice::ImplDrawTextBackground() covers the
    // run for outlined text as well.
    vcl::Font aFont(decorationFont());
    aFont.SetOutline(true);
    const std::string aContent = exportPage(textPage(
        aFont, u"Background"_ustr, {}, [](VirtualDevice& rDevice) {
            rDevice.SetTextFillColor(COL_YELLOW);
        }));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(2), aPaths.size());
    // The background is the only filled object and it is painted first.
    CPPUNIT_ASSERT_EQUAL(std::string("true"), attribute(aPaths.front(), "Fill"));
    CPPUNIT_ASSERT_EQUAL(std::string("false"), attribute(aPaths.front(), "Stroke"));
    CPPUNIT_ASSERT_EQUAL(std::string("false"), attribute(aPaths.back(), "Fill"));
    CPPUNIT_ASSERT_EQUAL(std::string("true"), attribute(aPaths.back(), "Stroke"));
    const std::vector<double> aBox = boundary(aPaths.front());
    CPPUNIT_ASSERT_LESS(double(constBaseline) / 1440.0 * 25.4, aBox[1]);
    CPPUNIT_ASSERT_GREATER(15.0, aBox[2]);
}

void DecorationTest::testOutlineShadow()
{
    // VCL paints the shadow copy of an outlined run with the same outline
    // rendering, only in the shadow colour, so the copy stays a contour.
    vcl::Font aFont(decorationFont());
    aFont.SetOutline(true);
    aFont.SetShadow(true);
    const std::string aContent = exportPage(textPage(aFont, u"Shadow"_ustr, {}));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(2), aPaths.size());
    std::vector<double> aText;
    std::vector<double> aCopy;
    for (const auto& rPath : aPaths)
    {
        CPPUNIT_ASSERT_EQUAL(std::string("false"), attribute(rPath, "Fill"));
        CPPUNIT_ASSERT_EQUAL(std::string("true"), attribute(rPath, "Stroke"));
        const std::vector<double> aColor = colorAttribute(rPath, "StrokeColor");
        CPPUNIT_ASSERT_EQUAL(size_t(3), aColor.size());
        // The shadow colour of a black text is COL_LIGHTGRAY (192).
        if (aColor[0] > 150.0 && aColor[1] > 150.0 && aColor[2] > 150.0)
            aCopy = boundary(rPath);
        else
        {
            CPPUNIT_ASSERT_LESS(60.0, aColor[0]);
            aText = boundary(rPath);
        }
    }
    CPPUNIT_ASSERT_EQUAL(size_t(4), aText.size());
    CPPUNIT_ASSERT_EQUAL(size_t(4), aCopy.size());
    // The copy of ImplDrawSpecialText() is painted below and to the right.
    CPPUNIT_ASSERT_GREATER(aText[0] + 0.1, aCopy[0]);
    CPPUNIT_ASSERT_GREATER(aText[1] + 0.1, aCopy[1]);
}

void DecorationTest::testVerticalUnderlineAbove()
{
    // OutputDevice::ImplDrawTextLines() passes Font::IsUnderlineAbove() to the
    // line drawing, which is true for vertical Japanese text: its underline is
    // drawn with the "above" metrics, i.e. above the baseline.
    vcl::Font aFont(decorationFont());
    aFont.SetVertical(true);
    aFont.SetLanguage(LANGUAGE_JAPANESE);
    aFont.SetUnderline(LINESTYLE_SINGLE);
    CPPUNIT_ASSERT(aFont.IsUnderlineAbove());
    const std::string aContent = exportPage(textPage(aFont, u"Vertical"_ustr, {}));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aPaths.size());
    const std::vector<double> aBox = boundary(aPaths.front());
    const double nBaseline = double(constBaseline) / 1440.0 * 25.4;
    // The whole line stays above the baseline instead of below it.
    CPPUNIT_ASSERT_LESS(nBaseline, aBox[1] + aBox[3]);
    CPPUNIT_ASSERT_GREATER(0.5, nBaseline - (aBox[1] + aBox[3]));
}

void DecorationTest::testDecorationColorFallbacks()
{
    // SetTextLineColor()/SetOverlineColor() without a colour reset the state to
    // "use the text colour", see OutputDevice::ImplDrawTextLine().
    vcl::Font aFont(decorationFont());
    aFont.SetUnderline(LINESTYLE_SINGLE);
    aFont.SetOverline(LINESTYLE_SINGLE);
    const std::string aContent = exportPage(textPage(
        aFont, u"Fallback"_ustr, {}, [](VirtualDevice& rDevice) {
            rDevice.SetTextColor(aRed);
            rDevice.SetTextLineColor();
            rDevice.SetOverlineColor();
        }));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(2), aPaths.size());
    for (const auto& rPath : aPaths)
    {
        const std::vector<double> aColor = colorAttribute(rPath, "StrokeColor");
        CPPUNIT_ASSERT_EQUAL(size_t(3), aColor.size());
        CPPUNIT_ASSERT_GREATER(200.0, aColor[0]);
        CPPUNIT_ASSERT_LESS(60.0, aColor[1]);
        CPPUNIT_ASSERT_LESS(60.0, aColor[2]);
    }
}

void DecorationTest::testSurrogatePairWordLineAndEmphasis()
{
    // U+20000 is one character but two UTF-16 units.  The word line mode and
    // the emphasis marks used to walk the advances (one entry per character)
    // with the UTF-16 text, so the two units of the surrogate pair were treated
    // as two words and got two marks, while the following space was counted
    // twice.
    const OUString aText(u"\U00020000 A"_ustr); // 4 UTF-16 units
    // 500 twips = 8.82 mm per unit, so the pair is 17.64 mm wide.
    const std::vector<tools::Long> aDX{ 500, 1000, 1500, 2000 };

    vcl::Font aWordLine(decorationFont());
    aWordLine.SetUnderline(LINESTYLE_SINGLE);
    aWordLine.SetWordLineMode(true);
    const std::string aUnderlineContent = exportPage(textPage(aWordLine, aText, aDX));
    CPPUNIT_ASSERT(!aUnderlineContent.empty());

    const std::vector<std::string> aUnderlines = objectsOfKind(aUnderlineContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aUnderlines.size());
    const std::vector<PathCommand> aSegments = commandsOf(aUnderlines.front());
    // Two words, each one straight sub path; the pair is not split and the
    // space is skipped exactly once.
    CPPUNIT_ASSERT_EQUAL(size_t(4), aSegments.size());
    CPPUNIT_ASSERT_EQUAL('M', aSegments[0].op);
    CPPUNIT_ASSERT_EQUAL('L', aSegments[1].op);
    CPPUNIT_ASSERT_EQUAL('M', aSegments[2].op);
    CPPUNIT_ASSERT_EQUAL('L', aSegments[3].op);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aSegments[0].points[0], 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(17.64, aSegments[1].points[0], 0.05);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(26.46, aSegments[2].points[0], 0.05);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(35.28, aSegments[3].points[0], 0.05);

    vcl::Font aMarked(decorationFont());
    aMarked.SetEmphasisMark(FontEmphasisMark::Dot);
    const std::string aMarkContent = exportPage(textPage(aMarked, aText, aDX));
    CPPUNIT_ASSERT(!aMarkContent.empty());

    const std::vector<std::string> aMarks = objectsOfKind(aMarkContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aMarks.size());
    std::vector<double> aMarkX;
    for (const PathCommand& rCommand : commandsOf(aMarks.front()))
    {
        if (rCommand.op == 'M' && rCommand.points.size() >= 2)
            aMarkX.push_back(rCommand.points[0]);
    }
    // One mark for the surrogate pair, one for A, and none for the space.
    CPPUNIT_ASSERT_EQUAL(size_t(2), aMarkX.size());
    CPPUNIT_ASSERT_LESS(17.64, aMarkX[0]);
    CPPUNIT_ASSERT_GREATER(26.46, aMarkX[1]);
    CPPUNIT_ASSERT_LESS(35.28, aMarkX[1]);
}

void DecorationTest::testShadowFollowsStretchedAdvances()
{
    // STRETCHTEXT records one width for the whole run.  The text and its shadow
    // copy are glyph outlines placed with the advances of the run, which for a
    // stretched run are far apart from the natural advances of the font.
    vcl::Font aFont(decorationFont());
    aFont.SetShadow(true);
    const std::string aContent = exportPage(stretchedTextPage(aFont, u"AB"_ustr, 4000));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aTexts = objectsOfKind(aContent, "TextObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aTexts.size());
    const std::vector<double> aAdvances = numbers(attribute(aTexts.front(), "DeltaX"));
    CPPUNIT_ASSERT_EQUAL(size_t(2), aAdvances.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(35.28, aAdvances[0], 0.05);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(35.28, aAdvances[1], 0.05);

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aPaths.size());
    const std::vector<double> aShadowBox = boundary(aPaths.front());
    // The copy reaches the right edge of the stretched run (70.56 mm), not the
    // natural width of the two letters (about 15 mm).
    CPPUNIT_ASSERT_GREATER(60.0, aShadowBox[2]);
    CPPUNIT_ASSERT_LESS(76.0, aShadowBox[2]);
    // The text object still covers the stretched run.
    const std::vector<double> aTextBox = boundary(aTexts.front());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(70.56, aTextBox[2] - 0.5, 0.6);
    // The shadow copy is painted below and to the right, as in VCL.
    CPPUNIT_ASSERT_GREATER(aTextBox[0], aShadowBox[0]);
    CPPUNIT_ASSERT_GREATER(aTextBox[1], aShadowBox[1]);
}

void DecorationTest::testReliefFollowsExplicitAdvances()
{
    // The offset copy of the relief effect is placed with a recorded DX array as
    // well; the natural advances of the font would compress it into the first
    // few millimetres of the run.
    vcl::Font aFont(decorationFont());
    aFont.SetRelief(FontRelief::Embossed);
    const std::string aContent = exportPage(textPage(aFont, u"AB"_ustr, { 500, 3000 }));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aTexts = objectsOfKind(aContent, "TextObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aTexts.size());
    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aPaths.size());
    CPPUNIT_ASSERT_EQUAL(std::string("true"), attribute(aPaths.front(), "Fill"));

    const std::vector<double> aReliefBox = boundary(aPaths.front());
    // 3000 twips are 52.9 mm; the copy reaches the right edge of that run.
    CPPUNIT_ASSERT_GREATER(40.0, aReliefBox[2]);
    CPPUNIT_ASSERT_LESS(58.0, aReliefBox[2]);
}

void DecorationTest::testSmallFontDoubleWaveAtRecordingDpi()
{
    // A two point double wave on the 720 dpi device of the recording: VCL takes
    // the wave height from the whole device pixels of the descent, divides it
    // into the two lines and keeps at least the line width of 720/300 pixels
    // between them.  The mapper used to keep the historical 1/300 inch pixel,
    // which made the two waves of a small font larger and put them at different
    // places.
    constexpr sal_Int32 nDPI = 720;
    vcl::Font aFont(u"Liberation Sans"_ustr, Size(0, 40)); // 2 pt
    aFont.SetUnderline(LINESTYLE_DOUBLEWAVE);
    const std::string aContent = exportPage(textPage(aFont, u"Wave"_ustr, {}), nDPI, nDPI);
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    // A double wave is two band objects, one per line, like a double underline.
    CPPUNIT_ASSERT_EQUAL(size_t(2), aPaths.size());

    // OutputDevice::ImplDrawWaveTextLine() on the recording device, in pixels.
    const double nPixel = 25.4 / nDPI;
    const DevicePixels aPixels = devicePixels(aFont, nDPI);
    CPPUNIT_ASSERT_GREATER(tools::Long(0), aPixels.descent);
    const double nOrg = aPixels.descent < 6
                            ? ((aPixels.descent == 1 || aPixels.descent == 2) ? aPixels.descent
                                                                             : 3)
                            : ((aPixels.descent * 50) + 50) / 100;
    const double nLineWidth = std::max<tools::Long>(1, nDPI / 300);
    double nWave = std::floor(nOrg / 3.0);
    if (nWave < 2.0)
        nWave = nOrg > 1.0 ? 2.0 : 1.0;
    double nDY = nOrg - 2.0 * nWave;
    if (nDY < nLineWidth)
        nDY = nLineWidth;
    double nDY2 = std::floor(nDY / 2.0);
    if (nDY2 < 1.0)
        nDY2 = 1.0;
    // The wave band is centred on the underline offset of the recording.
    const double nOffset = ((aPixels.descent / 2) + 1) * nPixel;
    const double nTop = nOffset - (nOrg / 2.0 + nLineWidth - nDY2) * nPixel;
    const double nHeight = nWave * nPixel;
    const std::vector<double> aExpectedCentres{ nTop + nHeight / 2.0,
                                                nTop + (nLineWidth + nDY + nWave / 2.0) * nPixel };

    std::vector<std::pair<double, double>> aBands; // minY, maxY of each wave
    for (const std::string& rPath : aPaths)
    {
        std::pair<double, double> aBand{ std::numeric_limits<double>::max(),
                                         -std::numeric_limits<double>::max() };
        bool bStarted = false;
        for (const PathCommand& rCommand : commandsOf(rPath))
        {
            if (rCommand.op == 'M' && rCommand.points.size() >= 2)
            {
                CPPUNIT_ASSERT(!bStarted);
                bStarted = true;
                aBand.first = rCommand.points[1];
                aBand.second = rCommand.points[1];
            }
            else if ((rCommand.op == 'L' || rCommand.op == 'B') && bStarted
                     && rCommand.points.size() >= 2)
            {
                aBand.first = std::min(aBand.first, rCommand.points[1]);
                aBand.second = std::max(aBand.second, rCommand.points[1]);
            }
        }
        CPPUNIT_ASSERT(bStarted);
        aBands.push_back(aBand);
        // The line is 720/300 device pixels wide.
        CPPUNIT_ASSERT_DOUBLES_EQUAL(nLineWidth * nPixel,
                                     std::stod(attribute(rPath, "LineWidth")), 0.001);
    }
    CPPUNIT_ASSERT_EQUAL(size_t(2), aBands.size());
    for (size_t i = 0; i < aBands.size(); ++i)
    {
        // Each wave is a triangle of the height VCL divides the wave into.
        CPPUNIT_ASSERT_DOUBLES_EQUAL(nHeight, aBands[i].second - aBands[i].first, 0.005);
        CPPUNIT_ASSERT_DOUBLES_EQUAL(aExpectedCentres[i], (aBands[i].first + aBands[i].second) / 2.0,
                                     0.01);
    }
    // The two waves stay apart instead of overlapping.
    CPPUNIT_ASSERT_GREATER(aBands[0].second, aBands[1].first);
}

void DecorationTest::testDiscEmphasisMarkAndUnderlineAtRecordingDpi()
{
    // A disc below the text at the 720 dpi device of the recording.  VCL puts
    // the mark one visible pixel (1 + 720/300) below the descent when the
    // emphasis area leaves that space free, and the underline keeps its own
    // metrics; the mapper used to assume a 1/300 inch pixel for both.
    constexpr sal_Int32 nDPI = 720;
    const double nPixel = 25.4 / nDPI;
    const vcl::Font aPlain(decorationFont());
    const DevicePixels aPixels = devicePixels(aPlain, nDPI);
    const tools::Long nEmphasisPixels
        = std::max<tools::Long>(((aPixels.ascent + aPixels.descent) * 250) / 1000, 1);
    const EmphasisMarkPixels aExpectedMark
        = emphasisMarkPixels(FontEmphasisMark::Disc | FontEmphasisMark::PosBelow, nEmphasisPixels,
                             nDPI);
    const double nExpectedTop = aPixels.descent * nPixel + aExpectedMark.yOffset * nPixel;
    const double nExpectedWidth = aExpectedMark.width * nPixel;
    CPPUNIT_ASSERT_GREATER(0.3, nExpectedWidth);
    const ExpectedDecorations aExpected = expectedDecorations(aPlain, nDPI);
    const double nBaseline = double(constBaseline) / 1440.0 * 25.4;

    for (const FontLineStyle eStyle : { LINESTYLE_SINGLE, LINESTYLE_DOUBLE })
    {
        vcl::Font aFont(aPlain);
        aFont.SetEmphasisMark(FontEmphasisMark::Disc | FontEmphasisMark::PosBelow);
        aFont.SetUnderline(eStyle);
        const std::string aContent = exportPage(textPage(aFont, u"M"_ustr, {}), nDPI, nDPI);
        CPPUNIT_ASSERT(!aContent.empty());

        const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
        CPPUNIT_ASSERT_EQUAL(eStyle == LINESTYLE_DOUBLE ? size_t(3) : size_t(2), aPaths.size());

        std::vector<double> aMarkBox;
        std::vector<std::vector<double>> aUnderlines;
        for (const std::string& rPath : aPaths)
        {
            if (attribute(rPath, "Fill") == "true")
                aMarkBox = boundary(rPath);
            else
                aUnderlines.push_back(boundary(rPath));
        }
        CPPUNIT_ASSERT_EQUAL(size_t(4), aMarkBox.size());
        CPPUNIT_ASSERT_EQUAL(eStyle == LINESTYLE_DOUBLE ? size_t(2) : size_t(1),
                             aUnderlines.size());

        // The mark is where vcl::font::EmphasisMark puts it, with its width.
        CPPUNIT_ASSERT_DOUBLES_EQUAL(nExpectedTop, aMarkBox[1], 0.04);
        CPPUNIT_ASSERT_DOUBLES_EQUAL(nExpectedWidth, aMarkBox[2], 0.06);
        CPPUNIT_ASSERT_DOUBLES_EQUAL(nExpectedWidth, aMarkBox[3], 0.06);

        // The underline follows the device pixel metrics and stays above the
        // mark; the below mark never covers it.
        for (const std::vector<double>& rLine : aUnderlines)
        {
            const double nCentre = rLine[1] + rLine[3] / 2.0;
            // A single underline is centred on its offset; the two lines of a
            // double underline straddle it, which the existing tests cover.
            if (eStyle == LINESTYLE_SINGLE)
                CPPUNIT_ASSERT_DOUBLES_EQUAL(nBaseline + aExpected.underlinePos, nCentre, 0.05);
            CPPUNIT_ASSERT_LESS(aMarkBox[1], nCentre);
        }
    }
}

void DecorationTest::testOutlineUnderlineAtQuarterTurn()
{
    // An outlined run that is turned by a quarter: the glyph contours, the
    // single underline and the single overline are vectors, and the two lines
    // have to straddle the contours of the rotated text instead of crossing it.
    vcl::Font aFont(decorationFont());
    aFont.SetOutline(true);
    aFont.SetUnderline(LINESTYLE_SINGLE);
    aFont.SetOverline(LINESTYLE_SINGLE);
    aFont.SetOrientation(900_deg10);
    const std::string aContent = exportPage(textPage(aFont, u"Outline"_ustr, {}));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aPaths = objectsOfKind(aContent, "PathObject");
    CPPUNIT_ASSERT_EQUAL(size_t(3), aPaths.size());

    std::vector<double> aGlyphs;
    std::vector<std::vector<double>> aLines;
    for (const std::string& rPath : aPaths)
    {
        // Outlined text is stroke only and so are its decorations.
        CPPUNIT_ASSERT_EQUAL(std::string("false"), attribute(rPath, "Fill"));
        CPPUNIT_ASSERT_EQUAL(std::string("true"), attribute(rPath, "Stroke"));
        if (countCommands(rPath, 'M') == 1 && countCommands(rPath, 'L') == 1)
            aLines.push_back(boundary(rPath));
        else
            aGlyphs = boundary(rPath);
    }
    CPPUNIT_ASSERT_EQUAL(size_t(4), aGlyphs.size());
    CPPUNIT_ASSERT_EQUAL(size_t(2), aLines.size());

    // Rotated by 90 degrees the run is higher than wide and both lines run
    // along the advance direction of the run.
    CPPUNIT_ASSERT_GREATER(aGlyphs[2], aGlyphs[3]);
    CPPUNIT_ASSERT_GREATER(15.0, aGlyphs[3]);
    for (const std::vector<double>& rLine : aLines)
    {
        CPPUNIT_ASSERT_LESS(1.0, rLine[2]);
        CPPUNIT_ASSERT_GREATER(10.0, rLine[3]);
        CPPUNIT_ASSERT_GREATER(aGlyphs[1] - 1.0, rLine[1]);
        CPPUNIT_ASSERT_LESS(aGlyphs[1] + aGlyphs[3] + 1.0, rLine[1] + rLine[3]);
    }
    // The overline is above the baseline, which a quarter turn maps to the left
    // of the underline (page x grows with the local y of the text).
    const std::vector<double>& rFirst = aLines[0];
    const std::vector<double>& rSecond = aLines[1];
    const double nLeft = std::min(rFirst[0], rSecond[0]);
    const double nRight = std::max(rFirst[0], rSecond[0]);
    CPPUNIT_ASSERT_GREATER(0.5, nRight - nLeft);
    CPPUNIT_ASSERT_GREATER(aGlyphs[0] - 1.0, nLeft);
    CPPUNIT_ASSERT_LESS(aGlyphs[0] + aGlyphs[2] + 1.0, nRight);
}

CPPUNIT_TEST_SUITE_REGISTRATION(DecorationTest);
}

/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
