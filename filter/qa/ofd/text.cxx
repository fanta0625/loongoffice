/* -*- Mode: C++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */
/*
 * This file is part of the LibreOffice project.
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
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
#include <vcl/metric.hxx>
#include <vcl/outdev.hxx>
#include <vcl/vclptr.hxx>
#include <vcl/virdev.hxx>

#include <test/bootstrapfixture.hxx>

#include <cppunit/extensions/HelperMacros.h>

#include <cctype>
#include <cmath>
#include <limits>
#include <span>
#include <sstream>
#include <string>
#include <vector>

using namespace css;

namespace
{
/** Writes one recorded page through the mapper and returns the whole OFD
    package. */
std::string exportPackage(const GDIMetaFile& rPage)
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
    return aPackageContent;
}

/** Writes one recorded page through the mapper and returns the page content of
    the resulting OFD package. */
std::string exportPage(const GDIMetaFile& rPage)
{
    return ofdtest::readPage(exportPackage(rPage), 0);
}

/// The PublicRes part of an exported package, with the font entries.
std::string exportPublicRes(const std::string& rPackage)
{
    std::string aContent;
    ofdtest::readEntry(rPackage, "Doc_0/PublicRes.xml", aContent);
    return aContent;
}

/// Records a page whose text is drawn with the relative map mode of a Calc
/// chart: the page map mode carries the origin of the printed block, the chart
/// plays its own metafile with a fine relative scale on top of it, and the chart
/// text is recorded in the local coordinates of the chart.  This is exactly the
/// action sequence of a chart inside a spreadsheet.
GDIMetaFile relativeMapModePage()
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(2400, 2400));

    GDIMetaFile aPage;
    aPage.Record(aDevice.get());
    aDevice->Push();
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM, Point(1905, 2540),
                                Fraction(1, 1), Fraction(1, 1)));
    // Chart primitives are replayed with a MapRelative map mode: scale
    // 15623541/15625000 and the origin of the chart (165, 7146).
    aDevice->SetMapMode(MapMode(MapUnit::MapRelative, Point(165, 7146),
                                Fraction(15623541, 15625000),
                                Fraction(199954473, 200000000)));
    aDevice->SetFont(vcl::Font(u"Liberation Sans"_ustr, Size(0, 353)));
    aDevice->DrawText(Point(9078, 806), u"Annual Revenue"_ustr);
    aDevice->Pop();
    aPage.Stop();
    return aPage;
}

sal_Int32 countOccurrences(const std::string& rContent, std::string_view rNeedle)
{
    sal_Int32 nCount = 0;
    for (size_t nPos = rContent.find(rNeedle); nPos != std::string::npos;
         nPos = rContent.find(rNeedle, nPos + rNeedle.size()))
        ++nCount;
    return nCount;
}

/// One text run of a test page: font and text.
struct Run
{
    vcl::Font font;
    OUString text;
};

/// All objects of one kind of a page, as their complete XML elements.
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

/// Value of an attribute of an XML element, e.g. ReadDirection of a TextObject.
std::string attribute(const std::string& rElement, std::string_view rName)
{
    const std::string aPattern = std::string(rName) + "=\"";
    const size_t nPosition = rElement.find(aPattern);
    if (nPosition == std::string::npos)
        return {};
    const size_t nStart = nPosition + aPattern.size();
    const size_t nEnd = rElement.find('"', nStart);
    if (nEnd == std::string::npos)
        return {};
    return rElement.substr(nStart, nEnd - nStart);
}

/// Numbers of a space separated attribute value, e.g. Boundary or DeltaY.
std::vector<double> numbersIn(const std::string& rValues)
{
    std::vector<double> aValues;
    std::istringstream aStream(rValues);
    std::string aToken;
    while (aStream >> aToken)
        aValues.push_back(std::stod(aToken));
    return aValues;
}

/** One text run recorded with the direction of the layout, the way Writer and
    Impress record vertical text (vertical font plus a quarter turn) and the way
    an RTL paragraph records its runs (layout mode BiDiRtl, plus TextOriginLeft
    for the runs an EditEngine records from the left edge). */
GDIMetaFile directedTextPage(const vcl::Font& rFont, const OUString& rText,
                             const std::vector<double>& rDXArray,
                             vcl::text::ComplexTextLayoutFlags nLayoutMode)
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(1200, 1200));

    GDIMetaFile aPage;
    aPage.Record(aDevice.get());
    aDevice->Push();
    aDevice->SetMapMode(MapMode(MapUnit::MapTwip));
    aDevice->SetFont(rFont);
    aDevice->SetLayoutMode(nLayoutMode);
    const std::span<const sal_Bool> aKashida;
    aDevice->DrawTextArray(Point(1000, 1000), rText, rDXArray, aKashida, 0, rText.getLength());
    aDevice->Pop();
    aPage.Stop();
    return aPage;
}

/// Records one page with the given runs, one line per run, in 1/100 mm.
GDIMetaFile textRunsPage(const std::vector<Run>& rRuns)
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(1200, 1200));

    GDIMetaFile aPage;
    aPage.Record(aDevice.get());
    aDevice->Push();
    aDevice->SetMapMode(MapMode(MapUnit::Map100thMM));
    tools::Long nY = 1000;
    for (const auto& rRun : rRuns)
    {
        aDevice->SetFont(rRun.font);
        aDevice->DrawText(Point(1000, nY), rRun.text);
        nY += 800;
    }
    aDevice->Pop();
    aPage.Stop();
    return aPage;
}

vcl::Font testFont(const OUString& rFamily, tools::Long nHeight = 400)
{
    return vcl::Font(rFamily, Size(0, nHeight));
}

/// Writer records its page in twips.  A font height and a DX array of that
/// metafile are logical units, not 1/100 mm.  Recording the page through a
/// VirtualDevice produces the same actions as the Writer renderer.
GDIMetaFile writerPage(bool bTextArray)
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(1200, 1200));

    GDIMetaFile aPage;
    aPage.Record(aDevice.get());
    aDevice->Push();
    aDevice->SetMapMode(MapMode(MapUnit::MapTwip));
    aDevice->SetFont(vcl::Font(u"宋体"_ustr, Size(0, 280))); // 14 pt in twips

    const Point aBaseline(1000, 1000); // twips
    if (bTextArray)
    {
        // Cumulative DX array of two characters, 280 twips each.
        const KernArray aDXArray{ 280, 560 };
        const std::span<const sal_Bool> aKashida;
        aDevice->DrawTextArray(aBaseline, u"测试"_ustr, aDXArray, aKashida, 0, 2);
    }
    else
    {
        // Without a recorded DX array the mapper measures the characters itself.
        aDevice->DrawText(aBaseline, u"测试"_ustr);
    }
    aDevice->Pop();
    aPage.Stop();
    return aPage;
}

/// Records a text run with a DX array that describes a ligature cluster the way
/// VCL does: the advance of the whole cluster is on its first character and the
/// following characters of the cluster have a zero advance.  This is what a
/// shaped fi/ffi glyph looks like in the recorded metafile.
GDIMetaFile ligaturePage(const OUString& rText, const KernArray& rDXArray)
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(1200, 1200));

    GDIMetaFile aPage;
    aPage.Record(aDevice.get());
    aDevice->Push();
    aDevice->SetMapMode(MapMode(MapUnit::MapTwip));
    aDevice->SetFont(vcl::Font(u"宋体"_ustr, Size(0, 280))); // 14 pt in twips

    const std::span<const sal_Bool> aKashida;
    aDevice->DrawTextArray(Point(1000, 1000), rText, rDXArray, aKashida, 0, rText.getLength());
    aDevice->Pop();
    aPage.Stop();
    return aPage;
}

/// A page whose font carries a character scaling the way Writer and EditEngine
/// record it.  Outside Windows the width of the font size is the horizontal
/// font size, so the scale is width / height; Windows records it relative to
/// the average character width of the face.
GDIMetaFile charScalePage(sal_Int16 nPercent)
{
    constexpr tools::Long nHeight = 280; // 14 pt in twips
    tools::Long nWidth = nHeight * nPercent / 100;
#ifdef _WIN32
    ScopedVclPtrInstance<VirtualDevice> aMeasure;
    aMeasure->SetMapMode(MapMode(MapUnit::MapTwip));
    aMeasure->SetFont(vcl::Font(u"宋体"_ustr, Size(0, nHeight)));
    nWidth = aMeasure->GetFontMetric().GetAverageFontWidth() * nPercent / 100;
#endif

    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(1200, 1200));

    GDIMetaFile aPage;
    aPage.Record(aDevice.get());
    aDevice->Push();
    aDevice->SetMapMode(MapMode(MapUnit::MapTwip));
    aDevice->SetFont(vcl::Font(u"宋体"_ustr, Size(nWidth, nHeight)));
    aDevice->DrawText(Point(1000, 1000), u"WXYZ"_ustr);
    aDevice->Pop();
    aPage.Stop();
    return aPage;
}

std::vector<double> numbersAfter(const std::string& rContent, std::string_view rName)
{
    std::vector<double> aValues;
    const size_t nAttribute = rContent.find(std::string(rName) + "=\"");
    if (nAttribute == std::string::npos)
        return aValues;
    size_t nPosition = nAttribute + rName.size() + 2;
    while (nPosition < rContent.size() && rContent[nPosition] != '"')
    {
        while (nPosition < rContent.size() && rContent[nPosition] == ' ')
            ++nPosition;
        const size_t nStart = nPosition;
        while (nPosition < rContent.size()
               && (std::isdigit(static_cast<unsigned char>(rContent[nPosition]))
                   || rContent[nPosition] == '.' || rContent[nPosition] == '-'))
            ++nPosition;
        if (nStart == nPosition)
            break;
        aValues.push_back(std::stod(rContent.substr(nStart, nPosition - nStart)));
    }
    return aValues;
}

/// Cumulative DX positions of a run on a device with the font and map unit of
/// the recording: the shaping and metrics VCL really reports for it.
std::vector<double> recordedPositions(const vcl::Font& rFont, const OUString& rText,
                                      MapUnit eUnit = MapUnit::MapTwip)
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetMapMode(MapMode(eUnit));
    aDevice->SetFont(rFont);
    KernArray aPositions;
    aDevice->GetTextArray(rText, &aPositions);
    return std::vector<double>(aPositions.begin(), aPositions.end());
}

/// A page whose text is recorded with the DX array of the real layout of the
/// recording device, the way Writer records a text portion.  bArray=false
/// records a plain TEXT action, so the mapper has to measure the advances
/// itself (the metric fallback).
GDIMetaFile shapedTextPage(const vcl::Font& rFont, const OUString& rText, bool bArray)
{
    const std::vector<double> aDX = recordedPositions(rFont, rText);
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(1200, 1200));

    GDIMetaFile aPage;
    aPage.Record(aDevice.get());
    aDevice->Push();
    aDevice->SetMapMode(MapMode(MapUnit::MapTwip));
    aDevice->SetFont(rFont);
    const Point aBaseline(1000, 1000);
    if (bArray && aDX.size() == size_t(rText.getLength()))
    {
        const std::span<const sal_Bool> aKashida;
        aDevice->DrawTextArray(aBaseline, rText, aDX, aKashida, 0, rText.getLength());
    }
    else
        aDevice->DrawText(aBaseline, rText);
    aDevice->Pop();
    aPage.Stop();
    return aPage;
}

/// Per character advances of a cumulative twip DX array in millimetres, the way
/// the mapper merges surrogate pairs before writing DeltaX.
std::vector<double> expectedCharacterAdvances(const OUString& rText,
                                              const std::vector<double>& rPositions)
{
    auto twipToMM = [](double nTwip) {
        return OutputDevice::LogicToLogic(Size(static_cast<tools::Long>(nTwip), 0),
                                          MapMode(MapUnit::MapTwip), MapMode(MapUnit::Map100thMM))
                   .Width()
               * 0.01;
    };
    std::vector<double> aAdvances;
    double nPrevious = 0.0;
    for (size_t i = 0; i < rPositions.size(); ++i)
    {
        if (i + 1 < rPositions.size())
        {
            const sal_Unicode cFirst = rText[sal_Int32(i)];
            if (cFirst >= 0xd800 && cFirst <= 0xdbff)
            {
                const double nNext = twipToMM(rPositions[i + 1]);
                aAdvances.push_back(nNext - nPrevious);
                nPrevious = nNext;
                ++i;
                continue;
            }
        }
        const double nPosition = twipToMM(rPositions[i]);
        aAdvances.push_back(nPosition - nPrevious);
        nPrevious = nPosition;
    }
    return aAdvances;
}

class TextMappingTest : public test::BootstrapFixture
{
public:
    void testWriterTwipFontSizeAndAdvances();
    void testWriterTwipFallbackAdvances();
    void testLigatureAdvances();
    void testCombiningMarkAdvances();
    void testRealFontLigatureAdvances();
    void testShapedGraphemeAdvances();
    void testGraphemeClusterAdvances();
    void testZeroAdvanceAtRunStart();
    void testCharScale();
    void testNoCharScale();
    void testEmptyFamilyFallback();
    void testEmptyFamilyCjkFallback();
    void testFamilyNamesUnchanged();
    void testSymbolRunHasOneRepresentation();
    void testPrivateUseTextOfNormalFontStaysText();
    void testVerticalRunUsesReadDirection();
    void testVerticalRunKeepsLatinGlyphsRotated();
    void testRotatedHorizontalRunKeepsItsCtm();
    void testRotatedRunFitsItsLocalBox();
    void testRtlRunUsesReadDirection();
    void testEditEngineRtlRunStartsAtItsLeftEdge();
    void testLatinRunOfRtlParagraphStaysHorizontal();
    void testHorizontalRunHasNoDirectionAttributes();
    void testRelativeMapModeKeepsChartOrigin();

    CPPUNIT_TEST_SUITE(TextMappingTest);
    CPPUNIT_TEST(testWriterTwipFontSizeAndAdvances);
    CPPUNIT_TEST(testWriterTwipFallbackAdvances);
    CPPUNIT_TEST(testLigatureAdvances);
    CPPUNIT_TEST(testCombiningMarkAdvances);
    CPPUNIT_TEST(testRealFontLigatureAdvances);
    CPPUNIT_TEST(testShapedGraphemeAdvances);
    CPPUNIT_TEST(testGraphemeClusterAdvances);
    CPPUNIT_TEST(testZeroAdvanceAtRunStart);
    CPPUNIT_TEST(testCharScale);
    CPPUNIT_TEST(testNoCharScale);
    CPPUNIT_TEST(testEmptyFamilyFallback);
    CPPUNIT_TEST(testEmptyFamilyCjkFallback);
    CPPUNIT_TEST(testFamilyNamesUnchanged);
    CPPUNIT_TEST(testSymbolRunHasOneRepresentation);
    CPPUNIT_TEST(testPrivateUseTextOfNormalFontStaysText);
    CPPUNIT_TEST(testVerticalRunUsesReadDirection);
    CPPUNIT_TEST(testVerticalRunKeepsLatinGlyphsRotated);
    CPPUNIT_TEST(testRotatedHorizontalRunKeepsItsCtm);
    CPPUNIT_TEST(testRotatedRunFitsItsLocalBox);
    CPPUNIT_TEST(testRtlRunUsesReadDirection);
    CPPUNIT_TEST(testEditEngineRtlRunStartsAtItsLeftEdge);
    CPPUNIT_TEST(testLatinRunOfRtlParagraphStaysHorizontal);
    CPPUNIT_TEST(testHorizontalRunHasNoDirectionAttributes);
    CPPUNIT_TEST(testRelativeMapModeKeepsChartOrigin);
    CPPUNIT_TEST_SUITE_END();
};

void TextMappingTest::testWriterTwipFontSizeAndAdvances()
{
    const std::string aContent = exportPage(writerPage(true));
    CPPUNIT_ASSERT(!aContent.empty());

    // 280 twips are 14 pt, which is 4.9389 mm, not 2.8 mm.
    const std::vector<double> aSizes = numbersAfter(aContent, "Size");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aSizes.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(4.94, aSizes[0], 0.0001);

    // DeltaX holds the advance of every character.  A cumulative DX array must
    // therefore be differenced, not written as is.
    const std::vector<double> aAdvances = numbersAfter(aContent, "DeltaX");
    CPPUNIT_ASSERT_EQUAL(size_t(2), aAdvances.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(4.94, aAdvances[0], 0.001);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(4.94, aAdvances[1], 0.001);
}

void TextMappingTest::testWriterTwipFallbackAdvances()
{
    const std::string aContent = exportPage(writerPage(false));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<double> aAdvances = numbersAfter(aContent, "DeltaX");
    CPPUNIT_ASSERT_EQUAL(size_t(2), aAdvances.size());

    // Both CJK characters have one em advance, so the second one must not
    // accumulate the position of the first one.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(aAdvances[0], aAdvances[1], 0.15);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(4.94, aAdvances[0], 0.15);
}

void TextMappingTest::testLigatureAdvances()
{
    // A DX array whose last entry stays on the first character describes a
    // three-character ligature cluster: 840 twips = 14.8167 mm for the whole run.
    const std::string aContent = exportPage(ligaturePage(u"ffi"_ustr, { 840.0, 840.0, 840.0 }));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<double> aAdvances = numbersAfter(aContent, "DeltaX");
    CPPUNIT_ASSERT_EQUAL(size_t(3), aAdvances.size());

    // The zero advances of the cluster must be split over its characters.
    double nTotal = 0.0;
    for (double nAdvance : aAdvances)
    {
        CPPUNIT_ASSERT(nAdvance > 0.0);
        nTotal += nAdvance;
    }
    // The whole run keeps the width VCL recorded for it.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(14.8167, nTotal, 0.01);

    // The first character no longer carries the whole cluster, and the last
    // character of the cluster is not lost.
    CPPUNIT_ASSERT(aAdvances[0] < nTotal);
    CPPUNIT_ASSERT(aAdvances[2] > 0.0);
}

void TextMappingTest::testCombiningMarkAdvances()
{
    // A combining acute accent really has no advance of its own and must keep
    // it: only the base character carries the width and moves on the baseline.
    const std::string aContent = exportPage(ligaturePage(u"a\u0301"_ustr, { 280.0, 280.0 }));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<double> aAdvances = numbersAfter(aContent, "DeltaX");
    CPPUNIT_ASSERT_EQUAL(size_t(2), aAdvances.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(4.94, aAdvances[0], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aAdvances[1], 0.0001);
}

void TextMappingTest::testRealFontLigatureAdvances()
{
    // The real shaping path of a Latin ligature: the DX array of the layout
    // already shares the glyph over the grapheme clusters it covers, so the
    // mapper must pass those advances through unchanged - for TEXTARRAY with a
    // recorded DX array and for the metric fallback of a plain TEXT action.
    const vcl::Font aFont(u"Liberation Sans"_ustr, Size(0, 280));
    const OUString aText(u"ffi"_ustr);
    const std::vector<double> aPositions = recordedPositions(aFont, aText);
    CPPUNIT_ASSERT_EQUAL(size_t(aText.getLength()), aPositions.size());
    const std::vector<double> aExpected = expectedCharacterAdvances(aText, aPositions);
    CPPUNIT_ASSERT_EQUAL(size_t(3), aExpected.size());
    double nRecordedTotal = 0.0;
    for (double nAdvance : aExpected)
        nRecordedTotal += nAdvance;
    CPPUNIT_ASSERT_GREATER(1.0, nRecordedTotal);

    for (const bool bArray : { true, false })
    {
        const std::string aContent = exportPage(shapedTextPage(aFont, aText, bArray));
        CPPUNIT_ASSERT(!aContent.empty());

        const std::vector<double> aActual = numbersAfter(aContent, "DeltaX");
        CPPUNIT_ASSERT_EQUAL(aExpected.size(), aActual.size());
        double nTotal = 0.0;
        for (size_t i = 0; i < aActual.size(); ++i)
        {
            // f, f and i are grapheme clusters of their own, so no advance may
            // be left at zero.
            CPPUNIT_ASSERT_GREATER(0.1, aActual[i]);
            CPPUNIT_ASSERT_DOUBLES_EQUAL(aExpected[i], aActual[i], 0.05);
            nTotal += aActual[i];
        }
        // The whole run keeps the width the layout recorded for it.
        CPPUNIT_ASSERT_DOUBLES_EQUAL(nRecordedTotal, nTotal, 0.05);
    }
}

void TextMappingTest::testShapedGraphemeAdvances()
{
    // Whatever the layout reports for a decomposed syllable, an emoji sequence
    // or a combining accent has to be left alone: the recording already shaped
    // those grapheme clusters and the mapper may not invent advances for the
    // code units inside one cluster.
    const vcl::Font aFont(u"Liberation Sans"_ustr, Size(0, 280));
    const OUString aTexts[] = { u"\u1112\u1161\u11ab"_ustr,
                                u"\U0001F44D\U0001F3FD"_ustr,
                                u"a\u0301"_ustr };
    for (const OUString& rText : aTexts)
    {
        const std::vector<double> aPositions = recordedPositions(aFont, rText);
        CPPUNIT_ASSERT_EQUAL(size_t(rText.getLength()), aPositions.size());
        const std::vector<double> aExpected = expectedCharacterAdvances(rText, aPositions);
        const std::string aContent = exportPage(shapedTextPage(aFont, rText, true));
        CPPUNIT_ASSERT(!aContent.empty());

        const std::vector<double> aActual = numbersAfter(aContent, "DeltaX");
        CPPUNIT_ASSERT_EQUAL(aExpected.size(), aActual.size());
        double nExpectedTotal = 0.0;
        double nActualTotal = 0.0;
        for (size_t i = 0; i < aActual.size(); ++i)
        {
            CPPUNIT_ASSERT_DOUBLES_EQUAL(aExpected[i], aActual[i], 0.05);
            nExpectedTotal += aExpected[i];
            nActualTotal += aActual[i];
        }
        CPPUNIT_ASSERT_DOUBLES_EQUAL(nExpectedTotal, nActualTotal, 0.05);
    }
}

void TextMappingTest::testGraphemeClusterAdvances()
{
    // A grapheme cluster the recording shaped as one glyph keeps the whole
    // advance on its first code point.  Splitting it over the other code units
    // (a Hangul jamo sequence, an emoji with a skin tone modifier) would draw
    // the parts of the cluster at different positions.
    struct Case
    {
        OUString text;
        std::vector<double> dx;
        std::vector<double> expected;
    };
    const Case aCases[] = {
        // Decomposed Hangul syllable U+1112 U+1161 U+11AB: one cluster, 4.94 mm.
        { u"\u1112\u1161\u11ab"_ustr, { 280.0, 280.0, 280.0 }, { 4.94, 0.0, 0.0 } },
        // Emoji with a skin tone modifier U+1F44D U+1F3FD (two surrogate pairs).
        { u"\U0001F44D\U0001F3FD"_ustr, { 280.0, 280.0, 280.0, 280.0 }, { 4.94, 0.0 } },
    };
    for (const Case& rCase : aCases)
    {
        const std::string aContent = exportPage(ligaturePage(rCase.text, rCase.dx));
        CPPUNIT_ASSERT(!aContent.empty());

        const std::vector<double> aActual = numbersAfter(aContent, "DeltaX");
        CPPUNIT_ASSERT_EQUAL(rCase.expected.size(), aActual.size());
        double nTotal = 0.0;
        for (size_t i = 0; i < aActual.size(); ++i)
        {
            CPPUNIT_ASSERT_DOUBLES_EQUAL(rCase.expected[i], aActual[i], 0.02);
            nTotal += aActual[i];
        }
        // The recorded total width and with it the position of every following
        // cluster stays unchanged.
        CPPUNIT_ASSERT_DOUBLES_EQUAL(4.94, nTotal, 0.02);
    }
}

void TextMappingTest::testZeroAdvanceAtRunStart()
{
    // A zero step at the very start of a run is recorded data, not a missing
    // advance.  Inventing a measured width for it grew the run and moved every
    // following character to the right.
    const std::string aContent = exportPage(ligaturePage(u"ab"_ustr, { 0.0, 280.0 }));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<double> aAdvances = numbersAfter(aContent, "DeltaX");
    CPPUNIT_ASSERT_EQUAL(size_t(2), aAdvances.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0, aAdvances[0], 0.0001);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(4.94, aAdvances[1], 0.02);

    // The text object is as wide as the recorded advance of the run, not as
    // wide as the measured letters.
    const std::vector<double> aBox = numbersAfter(aContent, "Boundary");
    CPPUNIT_ASSERT_EQUAL(size_t(4), aBox.size());
    CPPUNIT_ASSERT_LESS(6.0, aBox[2]);
}

void TextMappingTest::testCharScale()
{
    // A font whose width is half of its height is what Writer's 50 % character
    // scaling records; OFD has to draw the glyphs compressed.
    const std::string aContent = exportPage(charScalePage(50));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<double> aScales = numbersAfter(aContent, "HScale");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aScales.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.5, aScales[0], 0.01);

    // HScale only changes the glyphs; the advances are the widths VCL recorded
    // for the already compressed font and must stay as they are.
    const std::string aNormalContent = exportPage(charScalePage(100));
    const std::vector<double> aNormalAdvances = numbersAfter(aNormalContent, "DeltaX");
    const std::vector<double> aScaledAdvances = numbersAfter(aContent, "DeltaX");
    CPPUNIT_ASSERT_EQUAL(aNormalAdvances.size(), aScaledAdvances.size());
    double nNormalWidth = 0.0;
    double nScaledWidth = 0.0;
    for (size_t i = 0; i < aNormalAdvances.size(); ++i)
    {
        nNormalWidth += aNormalAdvances[i];
        nScaledWidth += aScaledAdvances[i];
    }
    CPPUNIT_ASSERT(nNormalWidth > 0.0);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.5, nScaledWidth / nNormalWidth, 0.1);
}

void TextMappingTest::testNoCharScale()
{
    // Unscaled text keeps the OFD default and writes no attribute at all.
    const std::string aContent = exportPage(charScalePage(100));
    CPPUNIT_ASSERT(!aContent.empty());
    CPPUNIT_ASSERT(aContent.find("HScale") == std::string::npos);
}

void TextMappingTest::testEmptyFamilyFallback()
{
    // A vcl::Font can carry no family name at all (drawinglayer
    // FontAttribute without a family, metafiles of other producers, an OFD input
    // without FontName).  An empty FontName in PublicRes.xml would let every
    // reader pick a font of its own, so the export has to name a family.
    vcl::Font aFont;
    aFont.SetFontSize(Size(0, 400));
    CPPUNIT_ASSERT(aFont.GetFamilyName().isEmpty());

    const std::string aPackage = exportPackage(textRunsPage({ { aFont, u"Plain text"_ustr } }));
    CPPUNIT_ASSERT(!aPackage.empty());
    const std::string aResources = exportPublicRes(aPackage);
    CPPUNIT_ASSERT(!aResources.empty());

    CPPUNIT_ASSERT(aResources.find("FontName=\"\"") == std::string::npos);
    CPPUNIT_ASSERT(aResources.find("FamilyName=\"\"") == std::string::npos);
    CPPUNIT_ASSERT(aResources.find("FontName=\"DejaVu Sans\"") != std::string::npos);
    CPPUNIT_ASSERT(aResources.find("FamilyName=\"DejaVu Sans\"") != std::string::npos);
    // One font, so the fallback is stable and not registered twice.
    CPPUNIT_ASSERT_EQUAL(sal_Int32(1), countOccurrences(aResources, "<ofd:Font "));

    // The run is still a text object that refers to that font.
    const std::string aPage = ofdtest::readPage(aPackage, 0);
    CPPUNIT_ASSERT_EQUAL(sal_Int32(1), countOccurrences(aPage, "<ofd:TextObject"));
    CPPUNIT_ASSERT(aPage.find("Plain text") != std::string::npos);
}

void TextMappingTest::testEmptyFamilyCjkFallback()
{
    // An unnamed CJK run is named after a CJK family: the generic sans serif
    // face of a Linux/Windows reader has no CJK glyphs.
    vcl::Font aFont;
    aFont.SetFontSize(Size(0, 400));

    const std::string aResources
        = exportPublicRes(exportPackage(textRunsPage({ { aFont, u"\u4e2d\u6587"_ustr } })));
    CPPUNIT_ASSERT(!aResources.empty());
    CPPUNIT_ASSERT(aResources.find("FontName=\"Noto Sans CJK SC\"") != std::string::npos);
    CPPUNIT_ASSERT(aResources.find("FontName=\"\"") == std::string::npos);
}

void TextMappingTest::testFamilyNamesUnchanged()
{
    // A recorded family name is written as it is: the fallback only fills in a
    // missing name.  Every family stays one entry, and Bold/Italic are the
    // attributes of the run.
    vcl::Font aSerif = testFont(u"Liberation Serif"_ustr);
    vcl::Font aCjk = testFont(u"\u5b8b\u4f53"_ustr);
    aCjk.SetWeight(WEIGHT_BOLD);
    vcl::Font aSerifBold = testFont(u"Liberation Serif"_ustr);
    aSerifBold.SetWeight(WEIGHT_BOLD);
    aSerifBold.SetItalic(ITALIC_NORMAL);

    const std::vector<Run> aRuns{ { aSerif, u"first"_ustr },
                                 { aCjk, u"\u4e2d\u6587"_ustr },
                                 { aSerifBold, u"third"_ustr } };
    const std::string aResources = exportPublicRes(exportPackage(textRunsPage(aRuns)));
    CPPUNIT_ASSERT(!aResources.empty());

    CPPUNIT_ASSERT(aResources.find("FontName=\"Liberation Serif\"") != std::string::npos);
    CPPUNIT_ASSERT(aResources.find("FontName=\"\u5b8b\u4f53\"") != std::string::npos);
    // Three entries: (Serif, normal), (\u5b8b\u4f53, bold), (Serif, bold italic).
    CPPUNIT_ASSERT_EQUAL(sal_Int32(3), countOccurrences(aResources, "<ofd:Font "));
    CPPUNIT_ASSERT_EQUAL(sal_Int32(2), countOccurrences(aResources, "Bold=\"true\""));
    CPPUNIT_ASSERT_EQUAL(sal_Int32(1), countOccurrences(aResources, "Italic=\"true\""));
    // Nothing was replaced by a generic family.
    CPPUNIT_ASSERT(aResources.find("DejaVu") == std::string::npos);
    CPPUNIT_ASSERT(aResources.find("Noto Sans") == std::string::npos);
    CPPUNIT_ASSERT(aResources.find("FontName=\"\"") == std::string::npos);
}

void TextMappingTest::testSymbolRunHasOneRepresentation()
{
    // Writer's bullets and the Wingdings/Webdings text of imported documents are
    // private use characters of a symbol face.  The package does not embed fonts,
    // so the run is either a text object that names the face or filled glyph
    // outlines - never both, and never the replacement box a font draws for a
    // code point it does not have (Writer's U+F0B7 is such a legacy bullet).
    vcl::Font aFont = testFont(u"OpenSymbol"_ustr);
    aFont.SetCharSet(RTL_TEXTENCODING_SYMBOL);

    const std::string aPackage = exportPackage(textRunsPage({ { aFont, u"\uf0b7"_ustr } }));
    CPPUNIT_ASSERT(!aPackage.empty());
    const std::string aPage = ofdtest::readPage(aPackage, 0);
    const sal_Int32 nText = countOccurrences(aPage, "<ofd:TextObject");
    const sal_Int32 nPath = countOccurrences(aPage, "<ofd:PathObject");
    CPPUNIT_ASSERT_EQUAL(sal_Int32(1), nText + nPath);

    const std::string aResources = exportPublicRes(aPackage);
    CPPUNIT_ASSERT(aResources.find("FontName=\"\"") == std::string::npos);
    if (nText)
    {
        // The recording font has no glyph for the character: the text stays and a
        // reader with a symbol face can still draw it.
        CPPUNIT_ASSERT(aResources.find("FontName=\"OpenSymbol\"") != std::string::npos);
        CPPUNIT_ASSERT(aPage.find("\xef\x82\xb7") != std::string::npos); // U+F0B7
    }
    else
    {
        // Glyph outlines, never the rectangular replacement glyph.
        const size_t nData = aPage.find("<ofd:AbbreviatedData>");
        CPPUNIT_ASSERT(nData != std::string::npos);
        CPPUNIT_ASSERT(aPage.find('B', nData) != std::string::npos);
    }
}

void TextMappingTest::testPrivateUseTextOfNormalFontStaysText()
{
    // Only symbol faces are converted: the text of an ordinary document keeps its
    // text object and its family name.
    const std::string aPackage
        = exportPackage(textRunsPage({ { testFont(u"Liberation Serif"_ustr), u"\uf0b7"_ustr } }));
    CPPUNIT_ASSERT(!aPackage.empty());

    const std::string aPage = ofdtest::readPage(aPackage, 0);
    CPPUNIT_ASSERT_EQUAL(sal_Int32(1), countOccurrences(aPage, "<ofd:TextObject"));
    CPPUNIT_ASSERT_EQUAL(sal_Int32(0), countOccurrences(aPage, "<ofd:PathObject"));
    CPPUNIT_ASSERT(exportPublicRes(aPackage).find("FontName=\"Liberation Serif\"")
                   != std::string::npos);
}

void TextMappingTest::testVerticalRunUsesReadDirection()
{
    // A vertical page of Writer and a vertical text box of Impress record the run
    // with a vertical font and a quarter turn: the advance runs down the column.
    // OFD has the same form (ReadDirection plus DeltaY), which keeps CJK glyphs
    // upright instead of turning the whole run.
    vcl::Font aFont(u"Noto Sans CJK SC"_ustr, Size(0, 280)); // 14 pt in twips
    aFont.SetVertical(true);
    aFont.SetOrientation(2700_deg10);
    const std::string aContent = exportPage(directedTextPage(
        aFont, u"\u4e2d\u6587\u6d4b\u8bd5"_ustr, { 280, 560, 840, 1120 },
        vcl::text::ComplexTextLayoutFlags::Default));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aTexts = objectsOfKind(aContent, "TextObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aTexts.size());
    const std::string& rObject = aTexts.front();
    CPPUNIT_ASSERT_EQUAL(std::string("90"), attribute(rObject, "ReadDirection"));
    // Upright CJK glyphs are not turned: no CharDirection, and the run is not a
    // rotated horizontal one either (no CTM).
    CPPUNIT_ASSERT(attribute(rObject, "CharDirection").empty());
    CPPUNIT_ASSERT(attribute(rObject, "CTM").empty());
    CPPUNIT_ASSERT(aContent.find("DeltaX=") == std::string::npos);

    // One advance per character along the column (280 twips = 4.9389 mm).
    const std::vector<std::string> aCodes = objectsOfKind(aContent, "TextCode");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aCodes.size());
    const std::vector<double> aAdvances = numbersIn(attribute(aCodes.front(), "DeltaY"));
    CPPUNIT_ASSERT_EQUAL(size_t(4), aAdvances.size());
    for (const double nAdvance : aAdvances)
        CPPUNIT_ASSERT_DOUBLES_EQUAL(4.9389, nAdvance, 0.005);

    // The object is axis aligned: one line wide and as long as the run.
    const std::vector<double> aBox = numbersIn(attribute(rObject, "Boundary"));
    CPPUNIT_ASSERT_EQUAL(size_t(4), aBox.size());
    // The run plus the padding of the object on both ends.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(4.0 * 4.9389 + 0.5, aBox[3], 0.05);
    CPPUNIT_ASSERT(aBox[2] < aBox[3]);
}

void TextMappingTest::testVerticalRunKeepsLatinGlyphsRotated()
{
    // Latin letters and digits have no upright vertical form: VCL turns them by
    // the orientation of the font, which OFD expresses as the CharDirection of
    // the run.
    vcl::Font aFont(u"Noto Sans CJK SC"_ustr, Size(0, 280));
    aFont.SetVertical(true);
    aFont.SetOrientation(2700_deg10);
    const std::vector<std::string> aObjects = objectsOfKind(
        exportPage(directedTextPage(aFont, u"AB"_ustr, { 280, 560 },
                                    vcl::text::ComplexTextLayoutFlags::Default)),
        "TextObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aObjects.size());
    CPPUNIT_ASSERT_EQUAL(std::string("90"), attribute(aObjects.front(), "ReadDirection"));
    CPPUNIT_ASSERT_EQUAL(std::string("90"), attribute(aObjects.front(), "CharDirection"));

    // A mixed run keeps its upright part upright and turns only the letters.
    const std::vector<std::string> aMixed
        = objectsOfKind(exportPage(directedTextPage(aFont, u"\u4e2dAB"_ustr, { 280, 560, 840 },
                                                   vcl::text::ComplexTextLayoutFlags::Default)),
                        "TextObject");
    CPPUNIT_ASSERT_EQUAL(size_t(2), aMixed.size());
    CPPUNIT_ASSERT(attribute(aMixed[0], "CharDirection").empty());
    CPPUNIT_ASSERT_EQUAL(std::string("90"), attribute(aMixed[1], "CharDirection"));
    CPPUNIT_ASSERT(aMixed[0].find("\u4e2d") != std::string::npos);
    CPPUNIT_ASSERT(aMixed[1].find("AB") != std::string::npos);
}

void TextMappingTest::testRotatedHorizontalRunKeepsItsCtm()
{
    // Writer's rotated characters and Draw/Impress rotated text are horizontal
    // runs with a rotated baseline: they keep the CTM mapping and must not turn
    // into vertical text.
    vcl::Font aFont(u"Liberation Serif"_ustr, Size(0, 280));
    aFont.SetOrientation(900_deg10);
    const std::string aContent = exportPage(directedTextPage(
        aFont, u"AB"_ustr, { 280, 560 }, vcl::text::ComplexTextLayoutFlags::Default));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aTexts = objectsOfKind(aContent, "TextObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aTexts.size());
    CPPUNIT_ASSERT(attribute(aTexts.front(), "ReadDirection").empty());
    CPPUNIT_ASSERT(attribute(aTexts.front(), "CharDirection").empty());
    CPPUNIT_ASSERT(!attribute(aTexts.front(), "CTM").empty());
    const std::vector<std::string> aCodes = objectsOfKind(aContent, "TextCode");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aCodes.size());
    CPPUNIT_ASSERT_EQUAL(size_t(2), numbersIn(attribute(aCodes.front(), "DeltaX")).size());
    CPPUNIT_ASSERT(aContent.find("DeltaY=") == std::string::npos);
}

void TextMappingTest::testRotatedRunFitsItsLocalBox()
{
    // page = Boundary.topLeft + CTM * local, so the pre-image of the Boundary
    // under the CTM is the box the local geometry of the run occupies.  For a
    // quarter turn that box is the run's width x line height rotated into the
    // page; the baseline has to stay inside it or a reader that keeps an object
    // inside its Boundary clips the text away.
    vcl::Font aFont(u"Liberation Sans"_ustr, Size(0, 280));
    aFont.SetOrientation(900_deg10);
    const std::string aContent = exportPage(directedTextPage(
        aFont, u"Rotated"_ustr, { 280, 560, 840, 1120, 1400, 1680, 1960 },
        vcl::text::ComplexTextLayoutFlags::Default));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aTexts = objectsOfKind(aContent, "TextObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aTexts.size());
    const std::vector<double> aBox = numbersIn(attribute(aTexts.front(), "Boundary"));
    const std::vector<double> aCtm = numbersIn(attribute(aTexts.front(), "CTM"));
    CPPUNIT_ASSERT_EQUAL(size_t(4), aBox.size());
    CPPUNIT_ASSERT_EQUAL(size_t(6), aCtm.size());

    // Invert the linear part of the CTM and map the four page corners of the
    // Boundary back into the local coordinates of the object.
    const double a = aCtm[0];
    const double b = aCtm[1];
    const double c = aCtm[2];
    const double d = aCtm[3];
    const double nDet = a * d - b * c;
    CPPUNIT_ASSERT_GREATER(1e-9, std::abs(nDet));
    const double aCorners[4][2] = { { aBox[0], aBox[1] },
                                    { aBox[0] + aBox[2], aBox[1] },
                                    { aBox[0], aBox[1] + aBox[3] },
                                    { aBox[0] + aBox[2], aBox[1] + aBox[3] } };
    double nMinX = std::numeric_limits<double>::max();
    double nMinY = nMinX;
    double nMaxX = -nMinX;
    double nMaxY = -nMinX;
    for (const auto& rCorner : aCorners)
    {
        const double nX = rCorner[0] - aBox[0];
        const double nY = rCorner[1] - aBox[1];
        const double nLocalX = (d * nX - c * nY) / nDet;
        const double nLocalY = (-b * nX + a * nY) / nDet;
        nMinX = std::min(nMinX, nLocalX);
        nMinY = std::min(nMinY, nLocalY);
        nMaxX = std::max(nMaxX, nLocalX);
        nMaxY = std::max(nMaxY, nLocalY);
    }
    // A quarter turn swaps the axes of the local box: its extent along x is the
    // height of the Boundary and its extent along y is the width.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(aBox[3], nMaxX - nMinX, 0.02);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(aBox[2], nMaxY - nMinY, 0.02);

    // The baseline of the run is inside that local box, one text padding (5 %
    // of the font size, at least 0.25 mm) from its leading edge.
    const size_t nCode = aTexts.front().find("<ofd:TextCode");
    CPPUNIT_ASSERT(nCode != std::string::npos);
    const std::string aCodeTag
        = aTexts.front().substr(nCode, aTexts.front().find('>', nCode) - nCode);
    const double nBaselineX = std::stod(attribute(aCodeTag, "X"));
    const double nBaselineY = std::stod(attribute(aCodeTag, "Y"));
    CPPUNIT_ASSERT_GREATER(nMinX - 0.01, nBaselineX);
    CPPUNIT_ASSERT_LESS(nMaxX + 0.01, nBaselineX);
    CPPUNIT_ASSERT_GREATER(nMinY - 0.01, nBaselineY);
    CPPUNIT_ASSERT_LESS(nMaxY + 0.01, nBaselineY);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.25, nBaselineX - nMinX, 0.02);
}

void TextMappingTest::testRtlRunUsesReadDirection()
{
    // An RTL paragraph records its runs in logical order with cumulative DX
    // positions, while VCL paints them from the right edge leftwards.  The export
    // says so (ReadDirection 180) instead of reversing the characters a second
    // time, and no advance is negative.
    vcl::Font aFont(u"Liberation Serif"_ustr, Size(0, 280));
    const OUString aArabic(u"\u0645\u0631\u062d\u0628\u0627"_ustr);
    const std::string aContent
        = exportPage(directedTextPage(aFont, aArabic, { 280, 560, 840, 1120, 1400 },
                                       vcl::text::ComplexTextLayoutFlags::BiDiRtl));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aTexts = objectsOfKind(aContent, "TextObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aTexts.size());
    CPPUNIT_ASSERT_EQUAL(std::string("180"), attribute(aTexts.front(), "ReadDirection"));

    // The characters stay in logical order and the run grows towards the left.
    const std::vector<std::string> aCodes = objectsOfKind(aContent, "TextCode");
    CPPUNIT_ASSERT_EQUAL(size_t(5), aCodes.size());
    OUString aText;
    std::vector<double> aX;
    for (const auto& rCode : aCodes)
    {
        const size_t nTagEnd = rCode.find('>');
        const size_t nEnd = rCode.find("</ofd:TextCode>");
        CPPUNIT_ASSERT(nTagEnd != std::string::npos && nEnd != std::string::npos);
        aText += OStringToOUString(rCode.substr(nTagEnd + 1, nEnd - nTagEnd - 1),
                                   RTL_TEXTENCODING_UTF8);
        aX.push_back(numbersIn(attribute(rCode, "X")).front());
    }
    CPPUNIT_ASSERT_EQUAL(aArabic, aText);
    for (size_t i = 1; i < aX.size(); ++i)
        CPPUNIT_ASSERT(aX[i] < aX[i - 1]);

    for (const auto& rCode : aCodes)
    {
        for (const double nAdvance : numbersIn(attribute(rCode, "DeltaX")))
            CPPUNIT_ASSERT(nAdvance >= 0.0);
        for (const double nAdvance : numbersIn(attribute(rCode, "DeltaY")))
            CPPUNIT_ASSERT(nAdvance >= 0.0);
    }
}

void TextMappingTest::testEditEngineRtlRunStartsAtItsLeftEdge()
{
    // VCL records where the run's origin is: `TextOriginLeft` says the point is
    // the left edge of the run's advance box.  Writer records an RTL portion at
    // the line end (BiDiRtl|BiDiStrong, no origin flag), EditEngine -- Draw and
    // Impress -- records it at the left edge and sets the flag
    // (`ImpEditEngine::ImplInitLayoutMode()`).  The exported object therefore
    // starts one run width to the left of the recorded point for Writer and at
    // the recorded point for Draw/Impress; taking the Writer convention for
    // both moved the RTL run of a Draw page one run width to the left.
    vcl::Font aFont(u"Liberation Serif"_ustr, Size(0, 280));
    const OUString aArabic(u"\u0645\u0631\u062d\u0628\u0627"_ustr);
    const std::vector<double> aDX{ 280, 560, 840, 1120, 1400 };
    using vcl::text::ComplexTextLayoutFlags;
    const std::string aWriter = exportPage(directedTextPage(
        aFont, aArabic, aDX, ComplexTextLayoutFlags::BiDiRtl | ComplexTextLayoutFlags::BiDiStrong));
    const std::string aEditEngine = exportPage(directedTextPage(
        aFont, aArabic, aDX,
        ComplexTextLayoutFlags::BiDiRtl | ComplexTextLayoutFlags::TextOriginLeft));
    CPPUNIT_ASSERT(!aWriter.empty());
    CPPUNIT_ASSERT(!aEditEngine.empty());

    const std::vector<std::string> aWriterTexts = objectsOfKind(aWriter, "TextObject");
    const std::vector<std::string> aEditEngineTexts = objectsOfKind(aEditEngine, "TextObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aWriterTexts.size());
    CPPUNIT_ASSERT_EQUAL(size_t(1), aEditEngineTexts.size());
    for (const std::string& rText : { aWriterTexts.front(), aEditEngineTexts.front() })
        CPPUNIT_ASSERT_EQUAL(std::string("180"), attribute(rText, "ReadDirection"));

    const std::vector<double> aWriterBox = numbersIn(attribute(aWriterTexts.front(), "Boundary"));
    const std::vector<double> aEditEngineBox
        = numbersIn(attribute(aEditEngineTexts.front(), "Boundary"));
    CPPUNIT_ASSERT_EQUAL(size_t(4), aWriterBox.size());
    CPPUNIT_ASSERT_EQUAL(size_t(4), aEditEngineBox.size());
    // Same size, and the EditEngine box starts exactly one run width (the local
    // box width minus the two pads) right of Writer's.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(aWriterBox[2], aEditEngineBox[2], 0.01);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(aWriterBox[1], aEditEngineBox[1], 0.01);
    const double nRunWidth = aEditEngineBox[2] - 2.0 * 0.25;
    CPPUNIT_ASSERT_DOUBLES_EQUAL(aWriterBox[0] + nRunWidth, aEditEngineBox[0], 0.03);

    // The character positions are local and identical in both objects: the flag
    // only moves the object, the run keeps its advance box.
    const std::vector<std::string> aWriterCodes = objectsOfKind(aWriter, "TextCode");
    const std::vector<std::string> aEditEngineCodes = objectsOfKind(aEditEngine, "TextCode");
    CPPUNIT_ASSERT_EQUAL(aWriterCodes.size(), aEditEngineCodes.size());
    for (size_t i = 0; i < aWriterCodes.size(); ++i)
        CPPUNIT_ASSERT_DOUBLES_EQUAL(numbersIn(attribute(aWriterCodes[i], "X")).front(),
                                     numbersIn(attribute(aEditEngineCodes[i], "X")).front(),
                                     0.001);
}

void TextMappingTest::testLatinRunOfRtlParagraphStaysHorizontal()
{
    // A Latin run inside an RTL paragraph keeps the direction of its own text:
    // the layout mode alone must not make it a right to left run.
    vcl::Font aFont(u"Liberation Serif"_ustr, Size(0, 280));
    const std::string aContent = exportPage(directedTextPage(
        aFont, u"Latin"_ustr, { 280, 560, 840, 1120, 1400 },
        vcl::text::ComplexTextLayoutFlags::BiDiRtl));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aTexts = objectsOfKind(aContent, "TextObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aTexts.size());
    CPPUNIT_ASSERT(attribute(aTexts.front(), "ReadDirection").empty());
}

void TextMappingTest::testHorizontalRunHasNoDirectionAttributes()
{
    // An ordinary horizontal run keeps the output it had before the vertical and
    // RTL support: no ReadDirection, no CharDirection, no DeltaY.
    const std::string aContent = exportPage(writerPage(true));
    CPPUNIT_ASSERT(!aContent.empty());
    const std::vector<std::string> aTexts = objectsOfKind(aContent, "TextObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aTexts.size());
    CPPUNIT_ASSERT(attribute(aTexts.front(), "ReadDirection").empty());
    CPPUNIT_ASSERT(attribute(aTexts.front(), "CharDirection").empty());
    CPPUNIT_ASSERT(aContent.find("DeltaY=") == std::string::npos);
}

void TextMappingTest::testRelativeMapModeKeepsChartOrigin()
{
    // A chart records its labels with a MapRelative map mode on top of the page
    // map mode.  OutputDevice::SetMapMode() divides the offset of the current map
    // mode by the relative scale and adds the origin of the relative map mode, so
    // the chart starts at 2070/100 mm and 9687/100 mm.  The offset times the
    // denominator leaves the 32 bit numerator of tools::Fraction, and computing
    // it with Fraction arithmetic wrapped around and put every chart label and
    // grid line of a Calc chart at the page origin.
    const std::string aContent = exportPage(relativeMapModePage());
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<std::string> aTexts = objectsOfKind(aContent, "TextObject");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aTexts.size());
    const std::vector<double> aBox = numbersIn(attribute(aTexts.front(), "Boundary"));
    CPPUNIT_ASSERT_EQUAL(size_t(4), aBox.size());
    // The chart starts at (1905 / scale + 165, 2540 / scale + 7146) = (2070, 9687)
    // and the label is at (111.2, 101.5) mm.  With the wrapped around offset
    // (the defect) the label ended up at (92.9, 4.1) mm, on top of the tables.
    CPPUNIT_ASSERT_DOUBLES_EQUAL(111.2, aBox[0], 0.5);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(101.5, aBox[1], 0.5);
}

CPPUNIT_TEST_SUITE_REGISTRATION(TextMappingTest);
}

/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
