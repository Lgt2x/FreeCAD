// SPDX-License-Identifier: LGPL-2.1-or-later

/**************************************************************************
 *                                                                         *
 *   Copyright (c) 2021-2023 FreeCAD Project Association                   *
 *                                                                         *
 *   This file is part of FreeCAD.                                         *
 *                                                                         *
 *   FreeCAD is free software: you can redistribute it and/or modify it    *
 *   under the terms of the GNU Lesser General Public License as           *
 *   published by the Free Software Foundation, either version 2.1 of the  *
 *   License, or (at your option) any later version.                       *
 *                                                                         *
 *   FreeCAD is distributed in the hope that it will be useful, but        *
 *   WITHOUT ANY WARRANTY; without even the implied warranty of            *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU      *
 *   Lesser General Public License for more details.                       *
 *                                                                         *
 *   You should have received a copy of the GNU Lesser General Public      *
 *   License along with FreeCAD. If not, see                               *
 *   <https://www.gnu.org/licenses/>.                                      *
 *                                                                         *
 ***************************************************************************/

// NOLINTNEXTLINE
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string_view>

#include "App/Metadata.h"
#include "Base/Exception.h"
#include "Base/FileInfo.h"

// NOLINTBEGIN(readability-named-parameter)

TEST(ContactTest, ContactDefaultConstruction)
{
    auto contact = App::Meta::Contact();
    ASSERT_EQ(contact.name, "");
    ASSERT_EQ(contact.email, "");
}

TEST(ContactTest, ContactParameterConstruction)
{
    auto contact = App::Meta::Contact("Name", "email@some.com");
    ASSERT_EQ(contact.name, "Name");
    ASSERT_EQ(contact.email, "email@some.com");
}

TEST(ContactTest, ContactNullElementConstruction)
{
    auto contact = App::Meta::Contact(nullptr);
    ASSERT_EQ(contact.name, "");
    ASSERT_EQ(contact.email, "");
}

TEST(ContactTest, ContactOperatorEquality)
{
    auto contact1 = App::Meta::Contact("Name", "Email");
    auto contact2 = App::Meta::Contact("Name", "Email");
    auto contact3 = App::Meta::Contact("NotName", "Email");
    auto contact4 = App::Meta::Contact("Name", "NotEmail");
    ASSERT_TRUE(contact1 == contact2);
    ASSERT_FALSE(contact1 == contact3);
    ASSERT_FALSE(contact1 == contact4);
}

TEST(LicenseTest, LicenseDefaultConstruction)
{
    auto contact = App::Meta::License();
    ASSERT_EQ(contact.name, "");
    ASSERT_EQ(contact.file, "");
}

TEST(LicenseTest, LicenseParameterConstruction)
{
    auto contact = App::Meta::License("Name", "path/to/file");
    ASSERT_EQ(contact.name, "Name");
    ASSERT_EQ(contact.file, "path/to/file");
}

TEST(LicenseTest, LicenseNullElementConstruction)
{
    auto contact = App::Meta::License(nullptr);
    ASSERT_EQ(contact.name, "");
    ASSERT_EQ(contact.file, "");
}

TEST(LicenseTest, LicenseOperatorEquality)
{
    auto license1 = App::Meta::License("Name", "path/to/file");
    auto license2 = App::Meta::License("Name", "path/to/file");
    auto license3 = App::Meta::License("NotName", "path/to/file");
    auto license4 = App::Meta::License("Name", "not/path/to/file");
    ASSERT_TRUE(license1 == license2);
    ASSERT_FALSE(license1 == license3);
    ASSERT_FALSE(license1 == license4);
}

TEST(UrlTest, UrlDefaultConstruction)
{
    auto url = App::Meta::Url();
    ASSERT_EQ(url.location, "");
    ASSERT_EQ(url.type, App::Meta::UrlType::website);
}

TEST(UrlTest, UrlParameterConstruction)
{
    auto url = App::Meta::Url("https://some.url", App::Meta::UrlType::documentation);
    ASSERT_EQ(url.location, "https://some.url");
    ASSERT_EQ(url.type, App::Meta::UrlType::documentation);
}

TEST(UrlTest, UrlNullElementConstruction)
{
    auto url = App::Meta::Url(nullptr);
    ASSERT_EQ(url.location, "");
}

TEST(UrlTest, UrlOperatorEquality)
{
    auto url1 = App::Meta::Url("https://some.url", App::Meta::UrlType::documentation);
    auto url2 = App::Meta::Url("https://some.url", App::Meta::UrlType::documentation);
    auto url3 = App::Meta::Url("https://not.some.url", App::Meta::UrlType::documentation);
    auto url4 = App::Meta::Url("https://some.url", App::Meta::UrlType::website);
    ASSERT_TRUE(url1 == url2);
    ASSERT_FALSE(url1 == url3);
    ASSERT_FALSE(url1 == url4);
}

TEST(VersionTest, VersionDefaultConstruction)
{
    auto version = App::Meta::Version();
    ASSERT_EQ(version.major, 0);
    ASSERT_EQ(version.minor, 0);
    ASSERT_EQ(version.patch, 0);
    ASSERT_EQ(version.suffix, "");
}

TEST(VersionTest, VersionParameterConstruction)
{
    auto version = App::Meta::Version(1, 2, 3, "delta");
    ASSERT_EQ(version.major, 1);
    ASSERT_EQ(version.minor, 2);
    ASSERT_EQ(version.patch, 3);
    ASSERT_EQ(version.suffix, "delta");
}

TEST(VersionTest, VersionStringConstruction)
{
    auto version = App::Meta::Version("1.2.3delta");
    ASSERT_EQ(version.major, 1);
    ASSERT_EQ(version.minor, 2);
    ASSERT_EQ(version.patch, 3);
    ASSERT_EQ(version.suffix, "delta");
}

TEST(VersionTest, VersionOperatorEqual)
{
    auto version1 = App::Meta::Version(1, 2, 3, "delta");
    auto version2 = App::Meta::Version(1, 2, 3, "delta");
    auto version3 = App::Meta::Version(1, 3, 3, "delta");
    auto version4 = App::Meta::Version(1, 2, 4, "delta");
    auto version5 = App::Meta::Version(1, 2, 3, "gamma");
    ASSERT_EQ(version1, version2);
    ASSERT_NE(version1, version3);
    ASSERT_NE(version1, version4);
    ASSERT_NE(version1, version5);
}

TEST(VersionTest, VersionOperatorComparison)
{
    auto version_2_3_4_delta = App::Meta::Version(2, 3, 4, "delta");
    auto version_1_3_4_delta = App::Meta::Version(1, 3, 4, "delta");
    auto version_3_3_4_delta = App::Meta::Version(3, 3, 4, "delta");
    auto version_2_2_4_delta = App::Meta::Version(2, 2, 4, "delta");
    auto version_2_4_4_delta = App::Meta::Version(2, 4, 4, "delta");
    auto version_2_3_3_delta = App::Meta::Version(2, 3, 3, "delta");
    // NOLINTNEXTLINE Five is not really a "magic number" in this test
    auto version_2_3_5_delta = App::Meta::Version(2, 3, 5, "delta");
    auto version_2_3_4_epsilon = App::Meta::Version(2, 3, 4, "epsilon");
    auto version_2_3_4_beta = App::Meta::Version(2, 3, 4, "beta");
    ASSERT_GT(version_2_3_4_delta, version_1_3_4_delta);
    ASSERT_LT(version_2_3_4_delta, version_3_3_4_delta);
    ASSERT_GT(version_2_3_4_delta, version_2_2_4_delta);
    ASSERT_LT(version_2_3_4_delta, version_2_4_4_delta);
    ASSERT_GT(version_2_3_4_delta, version_2_3_3_delta);
    ASSERT_LT(version_2_3_4_delta, version_2_3_5_delta);
    ASSERT_GT(version_2_3_4_delta, version_2_3_4_beta);
    ASSERT_LT(version_2_3_4_delta, version_2_3_4_epsilon);
}

// TODO: Test Dependency
// TODO: Test GenericMetadata

class MetadataTest: public ::testing::Test
{
protected:
    std::string GivenSimpleMetadataXMLString()
    {
        std::ostringstream stream;
        stream << "<?xml version=\"1.0\" encoding=\"utf-8\" standalone=\"no\" ?>\n"
               << "<package format=\"1\" xmlns=\"https://wiki.freecad.org/Package_Metadata\">\n"
               << "  <name>" << _name << "</name>\n"
               << "  <description>" << _description << "</description>\n"
               << "  <version>" << _version << "</version>\n"
               << "  <date>2022-01-07</date>\n"
               << "  <url type=\"repository\" "
                  "branch=\"main\">https://github.com/FreeCAD/FreeCAD</url>\n"
               << "</package>";
        return stream.str();
    }

    void AssertMetadataMatches(App::Metadata& testObject)
    {
        ASSERT_EQ(testObject.name(), _name);
        ASSERT_EQ(testObject.description(), _description);
        ASSERT_EQ(testObject.version(), App::Meta::Version(_version));
    }

private:
    std::string _name = "TestAddon";
    std::string _description = "A package.xml file for unit testing.";
    std::string _version = "1.2.3beta";
};

TEST_F(MetadataTest, MetadataInMemoryConstruction)
{
    auto xml = GivenSimpleMetadataXMLString();
    auto testObject = App::Metadata(std::string {xml});
    AssertMetadataMatches(testObject);
}

TEST_F(MetadataTest, MetadataAcceptsLegacyFormatIntegerSyntax)
{
    for (const std::string format : {"+1", " 1 "}) {
        const std::string xml = "<package format='" + format + "'><name>Test</name></package>";
        App::Metadata metadata(xml);
        EXPECT_EQ(metadata.name(), "Test");
    }

    EXPECT_THROW(App::Metadata {std::string {"<package format='1junk'/>"}}, Base::XMLBaseException);
}

TEST_F(MetadataTest, MetadataTreeOwnership)
{
    const std::string xml = "<package format='1'><description><![CDATA[A <description> & "
                            "more]]></description></package>";
    App::Metadata metadata(xml);
    EXPECT_EQ(metadata.description(), "A <description> & more");
    ASSERT_NE(metadata.dom(), nullptr);
    EXPECT_EQ(metadata.dom()->tag, "package");

    App::Metadata copy(metadata);
    EXPECT_EQ(copy.dom(), metadata.dom());
}

TEST_F(MetadataTest, MetadataElementConstructionIsBorrowed)
{
    const auto element = Base::ParseXMLBytes("<item><name>Content</name></item>");
    App::Metadata metadata(element.get(), 1);

    EXPECT_EQ(metadata.name(), "Content");
    EXPECT_EQ(metadata.dom(), nullptr);
}

TEST_F(MetadataTest, MetadataWriteRoundTrip)
{
    App::Metadata metadata;
    metadata.setName("Test & Addon");
    metadata.setType("Workbench");
    metadata.setDescription("A description with <markup> & text");
    metadata.setVersion(App::Meta::Version(1, 2, 3, "beta"));
    metadata.setDate("2026-12-23");
    metadata.addMaintainer(App::Meta::Contact("A & B", "maintainer@example.com"));

    App::Meta::Dependency dependency("OtherPackage");
    dependency.optional = false;
    dependency.dependencyType = App::Meta::DependencyType::addon;
    metadata.addDepend(dependency);

    App::Meta::GenericMetadata generic {"Generic & text"};
    generic.attributes["key"] = "A & B";
    metadata.addGenericMetadata("custom", generic);

    App::Metadata content;
    content.setName("Content item");
    metadata.addContentItem("item", content);

    const std::filesystem::path path = Base::FileInfo::getTempFileName();
    metadata.write(path);
    App::Metadata restored(path);
    std::filesystem::remove(path);

    EXPECT_EQ(restored.name(), "Test & Addon");
    EXPECT_EQ(restored.type(), "Workbench");
    EXPECT_EQ(restored.description(), "A description with <markup> & text");
    EXPECT_EQ(restored.version(), App::Meta::Version(1, 2, 3, "beta"));
    EXPECT_EQ(restored.date(), "2026-12-23");
    ASSERT_EQ(restored.maintainer().size(), 1);
    EXPECT_EQ(restored.maintainer()[0].name, "A & B");
    ASSERT_EQ(restored.depend().size(), 1);
    EXPECT_FALSE(restored.depend()[0].optional);
    EXPECT_EQ(restored.depend()[0].dependencyType, App::Meta::DependencyType::addon);

    const auto genericItems = restored["custom"];
    ASSERT_EQ(genericItems.size(), 1);
    EXPECT_EQ(genericItems[0].contents, "Generic & text");
    EXPECT_EQ(genericItems[0].attributes.at("key"), "A & B");

    const auto contentItems = restored.content();
    ASSERT_EQ(contentItems.size(), 1);
    EXPECT_EQ(contentItems.begin()->second.name(), "Content item");

    ASSERT_NE(restored.dom(), nullptr);
    constexpr std::string_view namespaceURI = "https://wiki.freecad.org/Package_Metadata";
    EXPECT_EQ(restored.dom()->namespaceURI, namespaceURI);
    for (const auto& child : restored.dom()->children) {
        EXPECT_EQ(child->namespaceURI, namespaceURI);
    }
}

TEST_F(MetadataTest, MetadataRejectsInvalidUtf8)
{
    std::string xml = "<package format='1'><name>";
    xml += "\xFF";
    xml += "</name></package>";

    EXPECT_THROW(App::Metadata {xml}, Base::XMLBaseException);
}

TEST_F(MetadataTest, MetadataRejectsExternalEntity)
{
    const std::filesystem::path secret = Base::FileInfo::getTempFileName();
    std::ofstream(secret) << "secret";
    const std::string path = secret.generic_string();
    const std::string url = (path.starts_with('/') ? "file://" : "file:///") + path;

    const std::string xml = R"(<!DOCTYPE package [<!ENTITY leak SYSTEM ")" + url
        + R"(">]><package format="1"><name>&leak;</name><version>1.0.0</version></package>)";

    EXPECT_THROW(App::Metadata {xml}, Base::XMLBaseException);
    std::filesystem::remove(secret);
}

// NOLINTEND(readability-named-parameter)
