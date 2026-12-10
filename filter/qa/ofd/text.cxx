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
#include <span>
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

class TextMappingTest : public test::BootstrapFixture
{
public:
    void testWriterTwipFontSizeAndAdvances();
    void testWriterTwipFallbackAdvances();
    void testLigatureAdvances();
    void testCombiningMarkAdvances();
    void testCharScale();
    void testNoCharScale();
    void testEmptyFamilyFallback();
    void testEmptyFamilyCjkFallback();
    void testFamilyNamesUnchanged();
    void testSymbolRunHasOneRepresentation();
    void testPrivateUseTextOfNormalFontStaysText();

    CPPUNIT_TEST_SUITE(TextMappingTest);
    CPPUNIT_TEST(testWriterTwipFontSizeAndAdvances);
    CPPUNIT_TEST(testWriterTwipFallbackAdvances);
    CPPUNIT_TEST(testLigatureAdvances);
    CPPUNIT_TEST(testCombiningMarkAdvances);
    CPPUNIT_TEST(testCharScale);
    CPPUNIT_TEST(testNoCharScale);
    CPPUNIT_TEST(testEmptyFamilyFallback);
    CPPUNIT_TEST(testEmptyFamilyCjkFallback);
    CPPUNIT_TEST(testFamilyNamesUnchanged);
    CPPUNIT_TEST(testSymbolRunHasOneRepresentation);
    CPPUNIT_TEST(testPrivateUseTextOfNormalFontStaysText);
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

CPPUNIT_TEST_SUITE_REGISTRATION(TextMappingTest);
}

/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
