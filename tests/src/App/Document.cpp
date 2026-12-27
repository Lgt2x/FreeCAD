// SPDX-License-Identifier: LGPL-2.1-or-later

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include <cstdio>
#include <fstream>

#include "App/Application.h"
#include "App/Document.h"
#include "App/MergeDocuments.h"
#include "App/StringHasher.h"
#include "Base/Writer.h"
#include <Base/Stream.h>
#include <src/App/InitApplication.h>
#include <src/TempDirectory.h>
#include <Base/ZipArchive.h>
#include <algorithm>

using ::testing::Eq;
using ::testing::Ne;

// NOLINTBEGIN(readability-magic-numbers)

class FakeWriter: public Base::Writer
{
    void writeFiles() override
    {}
    std::ostream& Stream() override
    {
        return std::cout;
    }
};

class DocumentTest: public ::testing::Test
{
protected:
    static void SetUpTestSuite()
    {
        tests::initApplication();
    }

    void SetUp() override
    {
        _docName = App::GetApplication().getUniqueDocumentName("test");
        _doc = App::GetApplication().newDocument(_docName.c_str(), "testUser");
    }

    void TearDown() override
    {
        App::GetApplication().closeDocument(_docName.c_str());
    }

    App::Document* doc()
    {
        return _doc;
    }

private:
    std::string _docName;
    App::Document* _doc {};
};


TEST_F(DocumentTest, addStringHasherIndicatesUnwrittenWhenNew)
{
    // Arrange
    App::StringHasherRef hasher(new App::StringHasher);

    // Act
    auto addResult = doc()->addStringHasher(hasher);

    // Assert
    EXPECT_TRUE(addResult.first);
    EXPECT_THAT(addResult.second, Ne(-1));
}

TEST_F(DocumentTest, addStringHasherIndicatesAlreadyWritten)
{
    // Arrange
    App::StringHasherRef hasher(new App::StringHasher);
    doc()->addStringHasher(hasher);

    // Act
    auto addResult = doc()->addStringHasher(hasher);

    // Assert
    EXPECT_FALSE(addResult.first);
}

TEST_F(DocumentTest, getStringHasherGivesExpectedHasher)
{
    // Arrange
    App::StringHasherRef hasher(new App::StringHasher);
    auto pair = doc()->addStringHasher(hasher);
    int index = pair.second;

    // Act
    auto foundHasher = doc()->getStringHasher(index);

    // Assert
    EXPECT_EQ(hasher, foundHasher);
}

TEST_F(DocumentTest, importObjectsRestoresSourceStringHasher)
{
    // Arrange
    auto& app = App::GetApplication();
    const std::string sourceName = app.getUniqueDocumentName("MergeSource");
    App::Document* source = app.newDocument(sourceName.c_str(), "testUser");
    App::StringHasherRef sourceHasher = source->getStringHasher();
    ASSERT_TRUE(sourceHasher);
    sourceHasher->setSaveAll(true);
    sourceHasher->getID("persisted element name");

    const std::string path = App::Application::getTempFileName();
    ASSERT_TRUE(source->saveAs(path.c_str()));
    const std::string savedPath = source->getFileName();
    app.closeDocument(sourceName.c_str());

    std::size_t restoredStringCount = 0;
    auto connection = doc()->signalFinishImportObjects.connect(
        [this, &restoredStringCount](const std::vector<App::DocumentObject*>&) {
            App::StringHasherRef importedHasher = doc()->getStringHasher(0);
            restoredStringCount = importedHasher ? importedHasher->size() : 0;
        }
    );

    // Act
    std::ifstream stream(savedPath, std::ios::in | std::ios::binary);
    ASSERT_TRUE(stream.is_open());
    App::MergeDocuments merge(doc());
    merge.importObjects(stream);

    // Assert
    EXPECT_GT(restoredStringCount, 0);
    connection.disconnect();
    std::remove(savedPath.c_str());
}

TEST_F(DocumentTest, RestoresDocumentAndEmbeddedDataWithReversedZipOrder)
{
    tests::TempDirectory directory("ReorderedFcstd");
    const auto originalPath = directory.string() + "/original.FCStd";
    const auto reorderedPath = directory.string() + "/reordered.FCStd";
    const std::string marker = "persisted embedded data";
    auto hasher = doc()->getStringHasher();
    hasher->setSaveAll(true);
    hasher->getID(marker.c_str());
    const auto expected = hasher->getIDMap();
    doc()->Comment.setValue("Reordered archive");
    ASSERT_TRUE(doc()->saveAs(originalPath.c_str()));
    {
        Base::ZipArchive original(originalPath);
        auto entries = original.entries();
        ASSERT_GT(entries.size(), 1);
        ASSERT_EQ(entries.front().name, "Document.xml");
        std::reverse(entries.begin(), entries.end());
        Base::ZipArchive reordered(reorderedPath, Base::ZipArchive::Mode::Create);
        for (const auto& entry : entries) {
            reordered.addEntry(entry.name, original.readEntry(entry.name));
        }
        reordered.close();
    }
    doc()->Comment.setValue("changed before restore");
    doc()->restore(reorderedPath.c_str());
    EXPECT_EQ(doc()->Comment.getStrValue(), "Reordered archive");
    const auto restored = doc()->getStringHasher()->getIDMap();
    ASSERT_EQ(restored.size(), expected.size());
    for (const auto& [id, value] : expected) {
        const auto found = restored.find(id);
        ASSERT_NE(found, restored.end());
        EXPECT_EQ(found->second.toString(), value.toString());
    }
}

TEST_F(DocumentTest, SavedDocumentHasArchiveComment)
{
    tests::TempDirectory directory("FcstdComment");
    const auto path = directory.string() + "/document.FCStd";
    ASSERT_TRUE(doc()->saveAs(path.c_str()));
    Base::ifstream input {Base::FileInfo(path), std::ios::binary};
    const std::string bytes(std::istreambuf_iterator<char>(input), {});
    EXPECT_TRUE(bytes.ends_with("FreeCAD Document"));
}

// NOLINTEND(readability-magic-numbers)
