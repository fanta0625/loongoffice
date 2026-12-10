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

#include <tools/fract.hxx>
#include <tools/mapunit.hxx>
#include <tools/stream.hxx>
#include <unotools/tempfile.hxx>
#include <vcl/font.hxx>
#include <vcl/gdimtf.hxx>
#include <vcl/kernarray.hxx>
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
    the resulting OFD package. */
std::string exportPage(const GDIMetaFile& rPage)
{
    utl::TempFileNamed aTarget;
    aTarget.EnableKillingFile();

    filter::ofd::Package aPackage;
    aPackage.startPage(210.0, 297.0);
    filter::ofd::MetaFileMapper aMapper(aPackage, 0, 210.0, 297.0);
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

class DecorationTest : public test::BootstrapFixture
{
public:
    void testSingleUnderline();
    void testUnderlineFollowsAdvances();
    void testDoubleUnderline();
    void testDottedUnderline();
    void testDashedUnderline();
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
    void testRotatedDecoration();

    CPPUNIT_TEST_SUITE(DecorationTest);
    CPPUNIT_TEST(testSingleUnderline);
    CPPUNIT_TEST(testUnderlineFollowsAdvances);
    CPPUNIT_TEST(testDoubleUnderline);
    CPPUNIT_TEST(testDottedUnderline);
    CPPUNIT_TEST(testDashedUnderline);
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
    CPPUNIT_TEST(testRotatedDecoration);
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

CPPUNIT_TEST_SUITE_REGISTRATION(DecorationTest);
}

/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
