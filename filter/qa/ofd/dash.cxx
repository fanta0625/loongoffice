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

#include <tools/mapunit.hxx>
#include <tools/stream.hxx>
#include <unotools/tempfile.hxx>
#include <vcl/gdimtf.hxx>
#include <vcl/lineinfo.hxx>
#include <vcl/outdev.hxx>
#include <vcl/vclptr.hxx>
#include <vcl/virdev.hxx>

#include <test/bootstrapfixture.hxx>

#include <cppunit/extensions/HelperMacros.h>

#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace
{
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

/** Records one line in twips, like a Writer page does, or in 1/100 mm units,
    like the Draw/Impress and chart recordings do. */
GDIMetaFile linePage(const LineInfo& rLineInfo, bool bPolyLine,
                     MapUnit eUnit = MapUnit::MapTwip)
{
    ScopedVclPtrInstance<VirtualDevice> aDevice;
    aDevice->SetOutputSizePixel(Size(1200, 1200));

    GDIMetaFile aPage;
    aPage.Record(aDevice.get());
    aDevice->Push();
    aDevice->SetMapMode(MapMode(eUnit));
    aDevice->SetLineColor(::Color(0x00, 0x00, 0x00));
    const tools::Polygon aPolygon({ Point(1000, 1000), Point(4000, 1000) });
    if (bPolyLine)
        aDevice->DrawPolyLine(aPolygon, rLineInfo);
    else
        aDevice->DrawLine(aPolygon[0], aPolygon[1], rLineInfo);
    aDevice->Pop();
    aPage.Stop();
    return aPage;
}

/// Reads the numbers of one quoted attribute of the first match.
std::vector<double> attributeNumbers(const std::string& rContent, std::string_view rName)
{
    std::vector<double> aValues;
    const size_t nAttribute = rContent.find(std::string(rName) + "=\"");
    if (nAttribute == std::string::npos)
        return aValues;
    size_t nPosition = nAttribute + rName.size() + 2;
    while (nPosition < rContent.size() && rContent[nPosition] != '"')
    {
        while (nPosition < rContent.size()
               && (rContent[nPosition] == ' ' || rContent[nPosition] == '\n'))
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

/// Reads the text of one quoted attribute of the first match.
std::string attributeText(const std::string& rContent, std::string_view rName)
{
    const size_t nAttribute = rContent.find(std::string(rName) + "=\"");
    if (nAttribute == std::string::npos)
        return {};
    const size_t nStart = nAttribute + rName.size() + 2;
    const size_t nEnd = rContent.find('"', nStart);
    if (nEnd == std::string::npos)
        return {};
    return rContent.substr(nStart, nEnd - nStart);
}

/// A twip length in millimetres, unrounded: dash lengths keep their fraction.
double twipsToMM(double nValue)
{
    return nValue * 25.4 / 1440.0;
}

/// One dash style as a LineInfo: the counted dash/dot pair representation used
/// by drawinglayer and Calc (dotted, dashed, long dashed, dash-dot, ...).
LineInfo dashLineInfo(sal_uInt16 nDashCount, double nDashLength, sal_uInt16 nDotCount,
                      double nDotLength)
{
    LineInfo aLineInfo(LineStyle::Dash, 40);
    aLineInfo.SetDashCount(nDashCount);
    aLineInfo.SetDashLen(nDashLength);
    aLineInfo.SetDotCount(nDotCount);
    aLineInfo.SetDotLen(nDotLength);
    aLineInfo.SetDistance(140);
    return aLineInfo;
}

class DashMappingTest : public test::BootstrapFixture
{
public:
    void testSolidLineHasNoDashPattern();
    void testLineInfoStylesBecomeDashPatterns();
    void testDashPatternUsesLineAction();
    void testLineStyleNoneIsNotStroked();
    void testDashPatternKeepsFractionalLengths();
    void testDashPatternAtCommonLengths();
    void testLineCapIsMapped();

    CPPUNIT_TEST_SUITE(DashMappingTest);
    CPPUNIT_TEST(testSolidLineHasNoDashPattern);
    CPPUNIT_TEST(testLineInfoStylesBecomeDashPatterns);
    CPPUNIT_TEST(testDashPatternUsesLineAction);
    CPPUNIT_TEST(testLineStyleNoneIsNotStroked);
    CPPUNIT_TEST(testDashPatternKeepsFractionalLengths);
    CPPUNIT_TEST(testDashPatternAtCommonLengths);
    CPPUNIT_TEST(testLineCapIsMapped);
    CPPUNIT_TEST_SUITE_END();
};

void DashMappingTest::testSolidLineHasNoDashPattern()
{
    LineInfo aLineInfo(LineStyle::Solid, 40);
    const std::string aContent = exportPage(linePage(aLineInfo, true));
    CPPUNIT_ASSERT(!aContent.empty());
    CPPUNIT_ASSERT(aContent.find("<ofd:PathObject") != std::string::npos);
    CPPUNIT_ASSERT(aContent.find("DashPattern=") == std::string::npos);

    // The line width is still converted through the action's map mode.
    const std::vector<double> aWidths = attributeNumbers(aContent, "LineWidth");
    CPPUNIT_ASSERT_EQUAL(size_t(1), aWidths.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(0.71, aWidths[0], 0.0001);
}

void DashMappingTest::testLineInfoStylesBecomeDashPatterns()
{
    struct Style
    {
        sal_uInt16 dashCount;
        double dashLength;
        sal_uInt16 dotCount;
        double dotLength;
        std::vector<double> expected; // in twips, converted to mm below
    };
    const std::vector<Style> aStyles{
        // dotted
        { 0, 0, 1, 280, { 280.0, 140.0 } },
        // dashed
        { 1, 560, 0, 0, { 560.0, 140.0 } },
        // long dashed
        { 1, 1120, 0, 0, { 1120.0, 140.0 } },
        // dash-dot
        { 1, 560, 1, 280, { 560.0, 140.0, 280.0, 140.0 } },
        // dash-dot-dot
        { 1, 560, 2, 280, { 560.0, 140.0, 280.0, 140.0, 280.0, 140.0 } },
    };

    for (const Style& rStyle : aStyles)
    {
        const LineInfo aLineInfo
            = dashLineInfo(rStyle.dashCount, rStyle.dashLength, rStyle.dotCount, rStyle.dotLength);
        const std::string aContent = exportPage(linePage(aLineInfo, true));
        CPPUNIT_ASSERT_MESSAGE("no page content", !aContent.empty());

        const std::vector<double> aPattern = attributeNumbers(aContent, "DashPattern");
        CPPUNIT_ASSERT_EQUAL(rStyle.expected.size(), aPattern.size());
        for (size_t i = 0; i < aPattern.size(); ++i)
            CPPUNIT_ASSERT_DOUBLES_EQUAL(twipsToMM(rStyle.expected[i]), aPattern[i], 0.001);
    }
}

void DashMappingTest::testDashPatternUsesLineAction()
{
    const LineInfo aLineInfo = dashLineInfo(1, 560, 0, 0);
    const std::string aContent = exportPage(linePage(aLineInfo, false));
    CPPUNIT_ASSERT(!aContent.empty());

    const std::vector<double> aPattern = attributeNumbers(aContent, "DashPattern");
    CPPUNIT_ASSERT_EQUAL(size_t(2), aPattern.size());
    CPPUNIT_ASSERT_DOUBLES_EQUAL(twipsToMM(560.0), aPattern[0], 0.001);
    CPPUNIT_ASSERT_DOUBLES_EQUAL(twipsToMM(140.0), aPattern[1], 0.001);
}

void DashMappingTest::testLineStyleNoneIsNotStroked()
{
    // VCL records a none line as a normal line action with LineStyle::NONE.
    // Nothing may be drawn for it, otherwise the line becomes solid.
    LineInfo aLineInfo(LineStyle::NONE, 40);
    const std::string aContent = exportPage(linePage(aLineInfo, true));
    CPPUNIT_ASSERT(!aContent.empty());
    CPPUNIT_ASSERT(aContent.find("<ofd:PathObject") == std::string::npos);
}

void DashMappingTest::testDashPatternKeepsFractionalLengths()
{
    // A 1/100 mm recording with a dash period below one logical unit: 0.4 and
    // 0.45 units are 0.004 mm and 0.0045 mm.  Rounding the lengths to whole
    // units before the conversion made both zero, so the pattern vanished and
    // the line was written solid.
    for (const bool bPolyLine : { false, true })
    {
        LineInfo aLineInfo(LineStyle::Dash, 40);
        aLineInfo.SetDashCount(1);
        aLineInfo.SetDashLen(0.4);
        aLineInfo.SetDotCount(0);
        aLineInfo.SetDistance(0.45);

        const std::string aContent
            = exportPage(linePage(aLineInfo, bPolyLine, MapUnit::Map100thMM));
        CPPUNIT_ASSERT_MESSAGE("no page content", !aContent.empty());

        const std::vector<double> aPattern = attributeNumbers(aContent, "DashPattern");
        CPPUNIT_ASSERT_EQUAL_MESSAGE("the dash pattern disappeared", size_t(2),
                                     aPattern.size());
        CPPUNIT_ASSERT_DOUBLES_EQUAL(0.004, aPattern[0], 0.00005);
        CPPUNIT_ASSERT_DOUBLES_EQUAL(0.0045, aPattern[1], 0.00005);

        // The recorded width is unaffected: it is still 40 units = 0.4 mm.
        const std::vector<double> aWidths = attributeNumbers(aContent, "LineWidth");
        CPPUNIT_ASSERT_EQUAL(size_t(1), aWidths.size());
        CPPUNIT_ASSERT_DOUBLES_EQUAL(0.4, aWidths[0], 0.0001);
    }
}

void DashMappingTest::testDashPatternAtCommonLengths()
{
    // Whole logical units in a 1/100 mm recording keep their exact millimetre
    // values: this is the period Writer tables and Draw/Impress borders use.
    for (const bool bPolyLine : { false, true })
    {
        const LineInfo aLineInfo = dashLineInfo(1, 40, 1, 20);

        const std::string aContent
            = exportPage(linePage(aLineInfo, bPolyLine, MapUnit::Map100thMM));
        CPPUNIT_ASSERT_MESSAGE("no page content", !aContent.empty());

        // dash 40 = 0.4 mm, gap 140 = 1.4 mm, dot 20 = 0.2 mm, gap 1.4 mm.
        const std::vector<double> aPattern = attributeNumbers(aContent, "DashPattern");
        const std::vector<double> aExpected{ 0.4, 1.4, 0.2, 1.4 };
        CPPUNIT_ASSERT_EQUAL(aExpected.size(), aPattern.size());
        for (size_t i = 0; i < aExpected.size(); ++i)
            CPPUNIT_ASSERT_DOUBLES_EQUAL(aExpected[i], aPattern[i], 0.0001);
    }
}

void DashMappingTest::testLineCapIsMapped()
{
    // VCL paints fat dashed lines with the cap recorded in the LineInfo, so a
    // dotted border with round ends must not become a butt capped pattern.
    struct CapStyle
    {
        css::drawing::LineCap eCap;
        const char* pName;
    };
    const CapStyle aStyles[] = {
        { css::drawing::LineCap_BUTT, "Butt" },
        { css::drawing::LineCap_ROUND, "Round" },
        { css::drawing::LineCap_SQUARE, "Square" },
    };

    for (const bool bSolid : { true, false })
    {
        for (const bool bPolyLine : { false, true })
        {
            for (const CapStyle& rStyle : aStyles)
            {
                LineInfo aLineInfo = bSolid ? LineInfo(LineStyle::Solid, 40)
                                            : dashLineInfo(1, 560, 0, 0);
                aLineInfo.SetLineCap(rStyle.eCap);

                const std::string aContent
                    = exportPage(linePage(aLineInfo, bPolyLine, MapUnit::Map100thMM));
                CPPUNIT_ASSERT_MESSAGE("no page content", !aContent.empty());
                CPPUNIT_ASSERT_EQUAL(std::string(rStyle.pName), attributeText(aContent, "Cap"));

                // The cap only changes the end style, not the period.
                const std::vector<double> aDashPattern
                    = attributeNumbers(aContent, "DashPattern");
                CPPUNIT_ASSERT_EQUAL(bSolid ? size_t(0) : size_t(2), aDashPattern.size());

                // The line runs 10 mm to 40 mm horizontally.  The object
                // grows by half the 0.4 mm width plus the 0.05 mm rounding
                // margin on every side, which is what leaves room for the
                // round and square caps.
                const std::vector<double> aBoundary = attributeNumbers(aContent, "Boundary");
                CPPUNIT_ASSERT_EQUAL(size_t(4), aBoundary.size());
                CPPUNIT_ASSERT_DOUBLES_EQUAL(0.5, aBoundary[3], 0.001);
            }
        }
    }
}

CPPUNIT_TEST_SUITE_REGISTRATION(DashMappingTest);
}

/* vim:set shiftwidth=4 softtabstop=4 expandtab: */
