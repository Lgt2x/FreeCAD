// SPDX-License-Identifier: LGPL-2.1-or-later

#include <filesystem>
#include <fstream>
#include <sstream>
#include <gtest/gtest.h>

#include "Base/XMLParser.h"
#include "Base/Exception.h"
#include "Base/FileInfo.h"
#include "Base/ParameterSchema.h"
#include "Base/XMLTools.h"
namespace fs = std::filesystem;

namespace
{
const std::string validParameterXML = R"(<?xml version="1.0" encoding="UTF-8" standalone="no" ?>)"
                                      "<FCParameters>"
                                      R"(<FCParamGroup Name="LogLevels">)"
                                      R"(<FCInt Name="Default" Value="2"/>)"
                                      R"(<FCText Name="AutoloadModule">PartDesignWorkbench</FCText>)"
                                      "</FCParamGroup>"
                                      "</FCParameters>";

fs::path writeXMLFile(const std::string& content)
{
    const fs::path tmpfile = Base::FileInfo::getTempFileName();
    std::ofstream fout(tmpfile);
    fout << content;
    fout.close();
    return tmpfile;
}

std::string fileUrl(const fs::path& path)
{
    const std::string name = path.generic_string();
    return (name.starts_with('/') ? "file://" : "file:///") + name;
}
}  // namespace

class XMLParserTest: public ::testing::Test
{
};

TEST_F(XMLParserTest, TestLoadValidDocument)
{
    fs::path tmpfile = writeXMLFile(validParameterXML);
    auto parsedXML = Base::ParseXMLFile(tmpfile);
    EXPECT_EQ(parsedXML->tag, "FCParameters");
    EXPECT_EQ(parsedXML->attrs.size(), 0);
    EXPECT_EQ(parsedXML->content.size(), 0);
    EXPECT_EQ(parsedXML->children.size(), 1);

    auto&& paramGroup = parsedXML->children[0];
    EXPECT_EQ(paramGroup->tag, "FCParamGroup");
    EXPECT_EQ(paramGroup->attrs.size(), 1);
    EXPECT_EQ(paramGroup->attrs["Name"], "LogLevels");
    EXPECT_EQ(paramGroup->content.size(), 0);
    EXPECT_EQ(paramGroup->children.size(), 2);

    auto&& intParam = paramGroup->children[0];
    EXPECT_EQ(intParam->tag, "FCInt");
    EXPECT_EQ(intParam->attrs.size(), 2);
    EXPECT_EQ(intParam->attrs["Name"], "Default");
    EXPECT_EQ(intParam->attrs["Value"], "2");
    EXPECT_EQ(intParam->content.size(), 0);
    EXPECT_EQ(intParam->children.size(), 0);

    auto&& strParam = paramGroup->children[1];
    EXPECT_EQ(strParam->tag, "FCText");
    EXPECT_EQ(strParam->attrs.size(), 1);
    EXPECT_EQ(strParam->attrs["Name"], "AutoloadModule");
    EXPECT_EQ(strParam->content, "PartDesignWorkbench");
    EXPECT_EQ(strParam->children.size(), 0);
}

TEST_F(XMLParserTest, TestLoadInvalidDocument)
{
    const std::string invalidParamFile = validParameterXML + "<Look mom, I'm not XML compliant!";
    fs::path tmpfile = writeXMLFile(invalidParamFile);
    EXPECT_THROW({ auto parsedXML = Base::ParseXMLFile(tmpfile); }, Base::XMLBaseException);
}

TEST_F(XMLParserTest, TestDoesNotLoadExternalDTD)
{
    const fs::path dtdFile = writeXMLFile(R"(<!ATTLIST FCParameters injected CDATA "external">)");
    const fs::path xmlFile = writeXMLFile(
        "<!DOCTYPE FCParameters SYSTEM \"" + dtdFile.generic_string()
        + "\">"
          "<FCParameters/>"
    );

    const auto parsedXML = Base::ParseXMLFile(xmlFile);
    EXPECT_FALSE(parsedXML->attrs.contains("injected"));
    fs::remove(xmlFile);
    fs::remove(dtdFile);
}

TEST_F(XMLParserTest, TestDoesNotLoadExternalEntity)
{
    const fs::path entityFile = writeXMLFile("external content");
    const fs::path xmlFile = writeXMLFile(
        "<!DOCTYPE FCParameters [<!ENTITY external SYSTEM \"" + entityFile.generic_string()
        + "\">]><FCParameters>&external;</FCParameters>"
    );

    EXPECT_THROW(Base::ParseXMLFile(xmlFile), Base::XMLBaseException);
    fs::remove(xmlFile);
    fs::remove(entityFile);
}

TEST_F(XMLParserTest, TestLoadEmptyDocument)
{
    const std::string emptyFile;
    fs::path tmpfile = writeXMLFile(emptyFile);
    EXPECT_THROW({ auto parsedXML = Base::ParseXMLFile(tmpfile); }, Base::XMLBaseException);
}

TEST_F(XMLParserTest, TestLoadInvalidPath)
{
    EXPECT_THROW(
        { auto parsedXML = Base::ParseXMLFile(Base::FileInfo::getTempFileName()); },
        Base::XMLBaseException
    );
}

TEST_F(XMLParserTest, TestLoadRejectsExternalEntity)
{
    const fs::path secret = writeXMLFile("secret");
    const fs::path tmpfile = writeXMLFile(
        R"(<!DOCTYPE FCParameters [<!ENTITY leak SYSTEM ")" + fileUrl(secret)
        + R"(">]><FCParameters>&leak;</FCParameters>)"
    );
    EXPECT_THROW({ auto parsedXML = Base::ParseXMLFile(tmpfile); }, Base::XMLBaseException);
    fs::remove(tmpfile);
    fs::remove(secret);
}

TEST_F(XMLParserTest, TestLoadRejectsEntityExpansion)
{
    const fs::path tmpfile = writeXMLFile(
        R"(<!DOCTYPE FCParameters [<!ENTITY a "aaaa">]><FCParameters>&a;</FCParameters>)"
    );
    EXPECT_THROW({ auto parsedXML = Base::ParseXMLFile(tmpfile); }, Base::XMLBaseException);
    fs::remove(tmpfile);
}

TEST_F(XMLParserTest, TestCheckValidFile)
{
    fs::path tmpfile = writeXMLFile(validParameterXML);
    auto parsedXML = Base::ParseXMLFile(tmpfile);

    auto res = Base::CheckXMLDocument(*parsedXML, ParameterSchema);
    EXPECT_FALSE(res.has_value());
}

TEST_F(XMLParserTest, TestCheckInvalidFile)
{
    fs::path tmpfile = writeXMLFile(validParameterXML);
    auto parsedXML = Base::ParseXMLFile(tmpfile);
    parsedXML->tag = "NotFCParameters";

    auto res = Base::CheckXMLDocument(*parsedXML, ParameterSchema);
    EXPECT_TRUE(res.has_value());
    EXPECT_TRUE(res.value().size() == 1);
    EXPECT_TRUE(res.value()[0].find("Unexpected XML structure detected") != std::string::npos);
}

TEST_F(XMLParserTest, TestWriteValidDocument)
{
    fs::path tmpfile = writeXMLFile(validParameterXML);
    auto parsedXML = Base::ParseXMLFile(tmpfile);

    const fs::path saveTo = Base::FileInfo::getTempFileName();
    Base::SaveXMLToFile(saveTo, *parsedXML);

    std::ifstream fin(saveTo);
    std::string line;
    std::getline(fin, line);
    EXPECT_EQ(line, R"(<?xml version="1.0" encoding="UTF-8" standalone="no" ?>)");
    std::getline(fin, line);
    EXPECT_EQ(line, R"(<FCParameters>)");
    std::getline(fin, line);
    EXPECT_EQ(line, "");
    std::getline(fin, line);
    line.erase(0, line.find_first_not_of(' '));
    EXPECT_EQ(line, R"(<FCParamGroup Name="LogLevels">)");
    std::getline(fin, line);
    line.erase(0, line.find_first_not_of(' '));
    EXPECT_EQ(line, R"(<FCInt Name="Default" Value="2"/>)");
    std::getline(fin, line);
    line.erase(0, line.find_first_not_of(' '));
    EXPECT_EQ(line, R"(<FCText Name="AutoloadModule">PartDesignWorkbench</FCText>)");
    std::getline(fin, line);
    line.erase(0, line.find_first_not_of(' '));
    EXPECT_EQ(line, R"(</FCParamGroup>)");
    std::getline(fin, line);
    EXPECT_EQ(line, "");
    std::getline(fin, line);
    EXPECT_EQ(line, "</FCParameters>");
}

TEST_F(XMLParserTest, TestWriteUTF8Content)
{
    Base::XMLElement xml;
    xml.tag = "FCParameters";
    auto text = std::make_unique<Base::XMLElement>();
    text->tag = "FCText";
    const std::string value = "caf\xC3\xA9-th\xC3\xA9\xC3\xA2tre";
    text->content = value;
    xml.children.emplace_back(std::move(text));

    const fs::path saveTo = Base::FileInfo::getTempFileName();
    Base::SaveXMLToFile(saveTo, xml);
    auto parsedXML = Base::ParseXMLFile(saveTo);

    ASSERT_EQ(parsedXML->children.size(), 1);
    EXPECT_EQ(parsedXML->children[0]->content, value);
}

TEST_F(XMLParserTest, ParseMemoryAndStream)
{
    const auto memory = Base::ParseXMLBytes(validParameterXML);
    std::istringstream input("prefix" + validParameterXML);
    input.ignore(6);
    const auto stream = Base::ParseXMLStream(input);
    EXPECT_EQ(memory->tag, stream->tag);
    ASSERT_EQ(stream->children.size(), 1);
    ASSERT_EQ(stream->children[0]->children.size(), 2);
    EXPECT_EQ(stream->children[0]->children[1]->content, "PartDesignWorkbench");
}

TEST_F(XMLParserTest, ParseNonSeekableStream)
{
    class NonSeekableBuffer: public std::streambuf
    {
    public:
        explicit NonSeekableBuffer(std::string& bytes)
        {
            setg(bytes.data(), bytes.data(), bytes.data() + bytes.size());
        }
    };
    std::string bytes = "<root><![CDATA[payload]]></root>";
    NonSeekableBuffer buffer(bytes);
    std::istream input(&buffer);
    EXPECT_EQ(Base::ParseXMLStream(input)->content, "payload");
}

TEST_F(XMLParserTest, ParseMemoryUsesExplicitLength)
{
    const std::string bytes = "<root/>not XML";
    EXPECT_EQ(Base::ParseXMLBytes(std::string_view(bytes.data(), 7))->tag, "root");
    EXPECT_THROW(Base::ParseXMLBytes(std::string_view()), Base::XMLBaseException);
}

TEST_F(XMLParserTest, ConcatenateTextAndCDATA)
{
    // The writer splits CDATA sections when the payload contains "]]>".
    const auto tree = Base::ParseXMLBytes(
        "<root> before <![CDATA[<raw>&]]><!-- separator -->"
        "<![CDATA[]]]]><![CDATA[>]]> after </root>"
    );
    EXPECT_EQ(tree->content, " before <raw>&]]> after ");
    EXPECT_TRUE(tree->children.empty());
    EXPECT_EQ(Base::ParseXMLBytes(Base::SaveXMLToString(*tree))->content, tree->content);
}

TEST_F(XMLParserTest, EmptyCDATAAndSiblingSubtrees)
{
    const auto tree = Base::ParseXMLBytes(
        "<root><first><![CDATA[]]></first><second><![CDATA[ data ]]></second></root>"
    );
    ASSERT_EQ(tree->children.size(), 2);
    EXPECT_TRUE(tree->children[0]->content.empty());
    EXPECT_EQ(tree->children[1]->content, " data ");
    EXPECT_EQ(Base::ParseXMLBytes(Base::SaveXMLToString(*tree->children[1]))->content, " data ");
}

TEST_F(XMLParserTest, LoadCDATAFromFile)
{
    const auto path = writeXMLFile("<root><![CDATA[ caf\xC3\xA9 & < > ]]></root>");
    const auto tree = Base::ParseXMLFile(path);
    EXPECT_EQ(tree->content, " caf\xC3\xA9 & < > ");
    fs::remove(path);
}

TEST_F(XMLParserTest, UTF8NamesAttributesAndContent)
{
    const std::string name = "caf\xC3\xA9";
    const std::string value = "th\xC3\xA9\xC3\xA2tre & < > \" '";
    Base::XMLElement tree;
    tree.tag = name;
    tree.attrs[name] = value;
    tree.content = value;
    const auto parsed = Base::ParseXMLBytes(Base::SaveXMLToString(tree));
    EXPECT_EQ(parsed->tag, name);
    EXPECT_EQ(parsed->attrs.at(name), value);
    EXPECT_EQ(parsed->content, value);
}

TEST_F(XMLParserTest, HonorDeclaredEncoding)
{
    const std::string bytes = "<?xml version=\"1.0\" encoding=\"ISO-8859-1\"?>"
                              "<root value=\"caf\xE9\">caf\xE9</root>";
    std::istringstream input(bytes);
    const auto tree = Base::ParseXMLStream(input);
    EXPECT_EQ(tree->content, "caf\xC3\xA9");
    EXPECT_EQ(tree->attrs.at("value"), "caf\xC3\xA9");
    EXPECT_EQ(Base::ParseXMLBytes(bytes)->content, tree->content);
}

TEST_F(XMLParserTest, RejectMalformedMemoryAndStream)
{
    EXPECT_THROW(Base::ParseXMLBytes(""), Base::XMLBaseException);
    EXPECT_THROW(Base::ParseXMLBytes("<root>"), Base::XMLBaseException);
    std::istringstream input("<root>");
    EXPECT_THROW(Base::ParseXMLStream(input), Base::XMLBaseException);
}

TEST_F(XMLParserTest, StreamReadFailures)
{
    std::istringstream input("<root/>");
    input.setstate(std::ios::badbit);
    EXPECT_THROW(Base::ParseXMLStream(input), Base::XMLBaseException);
    input.clear(std::ios::failbit);
    EXPECT_THROW(Base::ParseXMLStream(input), Base::XMLBaseException);
}

TEST_F(XMLParserTest, StreamWithEOFExceptions)
{
    std::istringstream input("<root>text</root>");
    input.exceptions(std::ios::badbit | std::ios::failbit);
    EXPECT_EQ(Base::ParseXMLStream(input)->content, "text");
}

TEST_F(XMLParserTest, RejectEntityExpansionInMemoryAndStream)
{
    const std::string xml = "<!DOCTYPE root [<!ENTITY a \"expanded\">]><root>&a;</root>";
    EXPECT_THROW(Base::ParseXMLBytes(xml), Base::XMLBaseException);
    std::istringstream input(xml);
    EXPECT_THROW(Base::ParseXMLStream(input), Base::XMLBaseException);
}

TEST_F(XMLParserTest, RejectExternalEntityInMemoryAndStream)
{
    const auto secret = writeXMLFile("secret");
    const std::string xml = "<!DOCTYPE root [<!ENTITY leak SYSTEM \"" + fileUrl(secret)
        + "\">]><root>&leak;</root>";
    EXPECT_THROW(Base::ParseXMLBytes(xml), Base::XMLBaseException);
    std::istringstream input(xml);
    EXPECT_THROW(Base::ParseXMLStream(input), Base::XMLBaseException);
    fs::remove(secret);
}

TEST_F(XMLParserTest, RejectInvalidTree)
{
    Base::XMLElement tree;
    tree.tag = "not a valid name";
    EXPECT_THROW(Base::SaveXMLToString(tree), Base::XMLBaseException);
}

TEST_F(XMLParserTest, EscapeXML)
{
    EXPECT_EQ(Base::EscapeXML(""), "");
    EXPECT_EQ(Base::EscapeXML("&<>\"'"), "&amp;&lt;&gt;&quot;&apos;");
    EXPECT_EQ(Base::EscapeXML("caf\xC3\xA9 \r\n\t"), "caf\xC3\xA9 \r\n\t");
}

TEST_F(XMLParserTest, RepeatedInitialization)
{
    Base::InitializeXML();
    Base::InitializeXML();
    EXPECT_EQ(Base::ParseXMLBytes("<root/>")->tag, "root");
}

TEST_F(XMLParserTest, EscapeXmlEmptyString)
{
    EXPECT_EQ(Base::EscapeXML(""), "");
}

TEST_F(XMLParserTest, EscapeXmlNoChangesForSafeText)
{
    EXPECT_EQ(Base::EscapeXML("abcXYZ_123"), "abcXYZ_123");
    EXPECT_EQ(Base::EscapeXML("hello world"), "hello world");
    EXPECT_EQ(Base::EscapeXML("line1\nline2\tend"), "line1\nline2\tend");
}

TEST_F(XMLParserTest, EscapeXmlEscapesAmpersand)
{
    EXPECT_EQ(Base::EscapeXML("&"), "&amp;");
    EXPECT_EQ(Base::EscapeXML("a&b"), "a&amp;b");
}

TEST_F(XMLParserTest, EscapeXmlEscapesLessThanAndGreaterThan)
{
    EXPECT_EQ(Base::EscapeXML("<"), "&lt;");
    EXPECT_EQ(Base::EscapeXML(">"), "&gt;");
    EXPECT_EQ(Base::EscapeXML("a<b"), "a&lt;b");
    EXPECT_EQ(Base::EscapeXML("a>b"), "a&gt;b");
    EXPECT_EQ(Base::EscapeXML("a<b>c"), "a&lt;b&gt;c");
}

TEST_F(XMLParserTest, EscapeXmlEscapesQuotes)
{
    EXPECT_EQ(Base::EscapeXML("\""), "&quot;");
    EXPECT_EQ(Base::EscapeXML("'"), "&apos;");
    EXPECT_EQ(Base::EscapeXML("a\"b"), "a&quot;b");
    EXPECT_EQ(Base::EscapeXML("a'b"), "a&apos;b");
}

TEST_F(XMLParserTest, EscapeXmlEscapesAllFiveInOneString)
{
    // input:  & < > " '
    EXPECT_EQ(Base::EscapeXML("&<>\"'"), "&amp;&lt;&gt;&quot;&apos;");
}

TEST_F(XMLParserTest, EscapeXmlDoesNotDoubleEscapeNewlyInsertedEntities)
{
    // This test specifically catches the classic bug where you replace
    // '<' with "&lt;" and then later replace '&' with "&amp;" and end up with "&amp;lt;".
    EXPECT_EQ(Base::EscapeXML("<"), "&lt;");
    EXPECT_EQ(Base::EscapeXML(">"), "&gt;");
    EXPECT_EQ(Base::EscapeXML("\""), "&quot;");
    EXPECT_EQ(Base::EscapeXML("'"), "&apos;");
}

TEST_F(XMLParserTest, EscapeXmlComplexMixedContent)
{
    const std::string in = "Tom & Jerry <\"fun\"> 'n' games";
    const std::string out = "Tom &amp; Jerry &lt;&quot;fun&quot;&gt; &apos;n&apos; games";
    EXPECT_EQ(Base::EscapeXML(in), out);
}

TEST_F(XMLParserTest, EscapeXmlMultipleAdjacentCharacters)
{
    EXPECT_EQ(Base::EscapeXML("&&&&"), "&amp;&amp;&amp;&amp;");
    EXPECT_EQ(Base::EscapeXML("<<<<"), "&lt;&lt;&lt;&lt;");
    EXPECT_EQ(Base::EscapeXML("\"\"''"), "&quot;&quot;&apos;&apos;");
}

TEST_F(XMLParserTest, EscapeXmlPreservesWhitespaceAndControlCommonInText)
{
    EXPECT_EQ(Base::EscapeXML(" a \r\n b \t c "), " a \r\n b \t c ");
}

TEST_F(XMLParserTest, LegacyUTF8Conversion)
{
    const std::string value = std::string(256, 'a') + " caf\xC3\xA9 \xF0\x9F\x98\x80";
    const auto converted = XMLTools::toXMLString(value.c_str());
    EXPECT_EQ(XMLTools::toStdString(converted.c_str()), value);
    EXPECT_TRUE(XMLTools::toXMLString("").empty());
    EXPECT_TRUE(XMLTools::toXMLString(nullptr).empty());
    EXPECT_TRUE(XMLTools::toStdString(nullptr).empty());
}

TEST_F(XMLParserTest, SharedLifecycle)
{
    XMLTools::initialize();
    const auto tree = Base::ParseXMLBytes("<root>text</root>");
    Base::TerminateXML();
    EXPECT_EQ(tree->content, "text");
    EXPECT_EQ(XMLTools::toStdString(XMLTools::toXMLString("text").c_str()), "text");
    XMLTools::terminate();
    EXPECT_EQ(Base::ParseXMLBytes(Base::SaveXMLToString(*tree))->content, "text");
}
