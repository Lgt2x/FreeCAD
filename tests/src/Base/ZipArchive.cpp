// SPDX-License-Identifier: LGPL-2.1-or-later

#include <gtest/gtest.h>

#include <Base/Exception.h>
#include <Base/FileInfo.h>
#include <Base/Stream.h>
#include <Base/ZipArchive.h>
#include <src/TempDirectory.h>
#include <src/ZipFixture.h>

#include <sstream>
#include <stdexcept>
#include <streambuf>

using Base::ZipArchive;

class ZipArchiveTest: public ::testing::Test
{
protected:
    tests::TempDirectory directory {"ZipArchiveTest"};
    std::string path = directory.string() + "/archive-\xc3\xa9.zip";

    void create()
    {
        ZipArchive archive(path, ZipArchive::Mode::Create);
        archive.addEntry("Document.xml", "<Document/>");
        archive.close();
    }

    std::string streamArchive()
    {
        return tests::legacyZipArchive();
    }
};

TEST_F(ZipArchiveTest, RoundTrip)
{
    const std::string binary("a\0b\xff", 4);
    {
        ZipArchive archive(path, ZipArchive::Mode::Create);
        archive.setCompressionLevel(9);
        archive.addEntry("Document.xml", "<Document/>");
        archive.addEntry("data/", {});
        archive.addEntry("data/\xc3\xa9.bin", binary, false);
        archive.addEntry("empty", {});
        archive.close();
        archive.close();
    }
    ZipArchive archive(path);
    const auto entries = archive.entries();
    ASSERT_EQ(entries.size(), 4);
    EXPECT_EQ(entries[0].name, "Document.xml");
    EXPECT_EQ(entries[0].size, 11);
    EXPECT_FALSE(entries[0].isDirectory);
    EXPECT_EQ(entries[1].name, "data/");
    EXPECT_TRUE(entries[1].isDirectory);
    EXPECT_EQ(entries[2].name, "data/\xc3\xa9.bin");
    EXPECT_EQ(entries[2].size, binary.size());
    EXPECT_EQ(archive.readEntry("data/\xc3\xa9.bin"), binary);
    EXPECT_TRUE(archive.readEntry("empty").empty());
    EXPECT_TRUE(archive.hasEntry("Document.xml"));
    EXPECT_FALSE(archive.hasEntry("document.xml"));
    EXPECT_FALSE(archive.hasEntry("\xc3\xa9.bin"));
    EXPECT_FALSE(archive.hasEntry("missing"));
    EXPECT_THROW(archive.readEntry("missing"), Base::FileException);
}

TEST_F(ZipArchiveTest, WritesInputImmediatelyAndRejectsDuplicateEntries)
{
    ZipArchive archive(path, ZipArchive::Mode::Create);
    std::string data = "original";
    archive.addEntry("data", data);
    data.assign("mutated");
    archive.addEntry("unique", "old");
    EXPECT_THROW(archive.addEntry("unique", "new"), Base::ValueError);
    archive.close();

    ZipArchive input(path);
    EXPECT_EQ(input.readEntry("data"), "original");
    EXPECT_EQ(input.readEntry("unique"), "old");
    EXPECT_EQ(input.entries().size(), 2);
}

TEST_F(ZipArchiveTest, StreamsLargeEntriesFromFiles)
{
    const std::string data(200000, 'x');
    const auto source = directory.string() + "/source-\xc3\xa9.bin";
    {
        Base::ofstream output(Base::FileInfo(source), std::ios::binary);
        output.write(data.data(), static_cast<std::streamsize>(data.size()));
        ASSERT_TRUE(output.good());
    }
    {
        ZipArchive archive(path, ZipArchive::Mode::Create);
        archive.addFile("data", source);
        archive.close();
    }
    ZipArchive archive(path);
    std::ostringstream output;
    archive.readEntry("data", output);
    EXPECT_EQ(output.str(), data);
}

TEST_F(ZipArchiveTest, ReplacesExistingArchive)
{
    create();
    {
        ZipArchive archive(path, ZipArchive::Mode::Create);
        archive.addEntry("replacement", "only entry");
        archive.close();
    }
    EXPECT_EQ(ZipArchive(path).entries().size(), 1);
}

TEST_F(ZipArchiveTest, DiscardsWithoutCommitting)
{
    create();
    {
        ZipArchive archive(path, ZipArchive::Mode::Create);
        archive.addEntry("Document.xml", "not committed");
    }
    EXPECT_EQ(ZipArchive(path).readEntry("Document.xml"), "<Document/>");
    {
        ZipArchive archive(path, ZipArchive::Mode::Create);
        archive.addEntry("replacement", "not committed");
        archive.discard();
        archive.discard();
        archive.close();
    }
    EXPECT_EQ(ZipArchive(path).readEntry("Document.xml"), "<Document/>");
}

TEST_F(ZipArchiveTest, CreatesEmptyArchive)
{
    ZipArchive archive(path, ZipArchive::Mode::Create);
    archive.close();
    EXPECT_TRUE(Base::FileInfo(path).exists());
    EXPECT_TRUE(ZipArchive(path).entries().empty());
}

TEST_F(ZipArchiveTest, ReadsEmptyArchiveWithComment)
{
    for (const std::size_t size : {1, 16, 65535}) {
        SCOPED_TRACE(size);
        std::string bytes("PK\005\006", 4);
        bytes.append(16, '\0');
        bytes.push_back(static_cast<char>(size & 0xff));
        bytes.push_back(static_cast<char>(size >> 8));
        bytes.append(size, 'x');
        std::istringstream input(bytes);
        ZipArchive archive(input);
        EXPECT_TRUE(archive.entries().empty());
        std::istringstream embedded("prefix" + bytes + "suffix");
        EXPECT_TRUE(ZipArchive(embedded, 6, 6).entries().empty());
    }
}

TEST_F(ZipArchiveTest, WritesArchiveComments)
{
    for (const bool withEntry : {false, true}) {
        for (const auto& comment :
             {std::string(), std::string("FreeCAD Document"), std::string(65535, 'x')}) {
            SCOPED_TRACE(::testing::Message() << "entry=" << withEntry << " size=" << comment.size());
            {
                ZipArchive archive(path, ZipArchive::Mode::Create);
                archive.setComment("replaced comment");
                if (withEntry) {
                    archive.addEntry("data", "payload");
                }
                archive.setComment(comment);
                EXPECT_THROW(archive.setComment(std::string(65536, 'x')), Base::ValueError);
                EXPECT_THROW(archive.setComment(std::string("a\0b", 3)), Base::ValueError);
                archive.close();
                EXPECT_THROW(archive.setComment("closed"), Base::RuntimeError);
            }
            Base::ifstream input {Base::FileInfo(path), std::ios::binary};
            const std::string data(std::istreambuf_iterator<char>(input), {});
            ASSERT_GE(data.size(), 22 + comment.size());
            const auto end = data.size() - 22 - comment.size();
            EXPECT_EQ(tests::zipInteger(data, end, 4), 0x06054b50U);
            EXPECT_EQ(tests::zipInteger(data, end + 20, 2), comment.size());
            EXPECT_EQ(data.substr(end + 22), comment);
            ZipArchive archive(path);
            EXPECT_THROW(archive.setComment("read-only"), Base::RuntimeError);
            EXPECT_EQ(archive.entries().size(), withEntry ? 1 : 0);
        }
    }
}

TEST_F(ZipArchiveTest, RejectsInvalidArchivesAndPaths)
{
    EXPECT_THROW(ZipArchive {path}, Base::FileException);
    EXPECT_THROW(ZipArchive {""}, Base::ValueError);
    EXPECT_THROW(ZipArchive(std::string("a\0b", 3)), Base::ValueError);
    {
        Base::ofstream output {Base::FileInfo(path)};
        output << "not a ZIP archive";
    }
    EXPECT_THROW(ZipArchive {path}, Base::FileException);
}

TEST_F(ZipArchiveTest, RejectsInvalidArgumentsWithoutChangingArchive)
{
    ZipArchive archive(path, ZipArchive::Mode::Create);
    EXPECT_THROW(archive.addEntry("", "data"), Base::ValueError);
    EXPECT_THROW(archive.addEntry(std::string("a\0b", 3), "data"), Base::ValueError);
    EXPECT_THROW(archive.setCompressionLevel(-2), Base::ValueError);
    EXPECT_THROW(archive.setCompressionLevel(10), Base::ValueError);
    EXPECT_THROW(archive.addFile("data", ""), Base::ValueError);
    archive.close();
    EXPECT_TRUE(ZipArchive(path).entries().empty());
}

TEST_F(ZipArchiveTest, RejectsOperationsInWrongState)
{
    create();
    ZipArchive input(path);
    EXPECT_THROW(input.addEntry("data", "data"), Base::RuntimeError);
    EXPECT_THROW(input.addFile("data", path), Base::RuntimeError);
    input.close();
    EXPECT_THROW(input.entries(), Base::RuntimeError);
    EXPECT_THROW(input.hasEntry("data"), Base::RuntimeError);
    EXPECT_THROW(input.readEntry("data"), Base::RuntimeError);

    ZipArchive output(path, ZipArchive::Mode::Create);
    EXPECT_THROW(output.entries(), Base::RuntimeError);
    EXPECT_THROW(output.readEntry("Document.xml"), Base::RuntimeError);
    EXPECT_THROW(output.openEntry("Document.xml"), Base::RuntimeError);
    output.discard();
    EXPECT_THROW(output.addEntry("data", "data"), Base::RuntimeError);
}

TEST_F(ZipArchiveTest, ReportsOutputFailures)
{
    create();
    ZipArchive archive(path);
    std::ostringstream output;
    output.setstate(std::ios::badbit);
    EXPECT_THROW(archive.readEntry("Document.xml", output), Base::FileException);
    EXPECT_EQ(archive.readEntry("Document.xml"), "<Document/>");

    class RejectingBuffer: public std::streambuf
    {
        std::streamsize xsputn(const char*, std::streamsize) override
        {
            return 0;
        }
    } buffer;
    std::ostream throwingOutput(&buffer);
    throwingOutput.exceptions(std::ios::badbit | std::ios::failbit);
    EXPECT_THROW(archive.readEntry("Document.xml", throwingOutput), Base::FileException);
}

TEST_F(ZipArchiveTest, ReportsCorruptEntryData)
{
    const std::string payload = "unique stored payload";
    {
        ZipArchive output(path, ZipArchive::Mode::Create);
        output.addEntry("data", payload, false);
        output.close();
    }
    std::string bytes;
    {
        Base::ifstream input(Base::FileInfo(path), std::ios::binary);
        std::ostringstream content;
        content << input.rdbuf();
        bytes = content.str();
    }
    const auto offset = bytes.find(payload);
    ASSERT_NE(offset, std::string::npos);
    bytes[offset] ^= 1;
    {
        Base::ofstream output(Base::FileInfo(path), std::ios::binary);
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        ASSERT_TRUE(output.good());
    }
    ZipArchive archive(path);
    EXPECT_THROW(archive.readEntry("data"), Base::FileException);
    auto entry = archive.openEntry("data");
    char content[64];
    EXPECT_THROW(entry->read(content, sizeof(content)), Base::FileException);
}

TEST_F(ZipArchiveTest, ReadsSourceFilesImmediately)
{
    const auto source = directory.string() + "/source";
    {
        Base::ofstream output {Base::FileInfo(source)};
        output << "data";
    }
    ZipArchive archive(path, ZipArchive::Mode::Create);
    archive.addFile("data", source);
    ASSERT_TRUE(Base::FileInfo(source).deleteFile());
    archive.close();
    EXPECT_EQ(ZipArchive(path).readEntry("data"), "data");
}

TEST_F(ZipArchiveTest, ReadsSeekableStream)
{
    std::istringstream input(streamArchive());
    input.seekg(7);  // Opening is relative to the whole stream, not the current position.
    ZipArchive archive(input);
    ASSERT_EQ(archive.entries().size(), 3);
    EXPECT_EQ(archive.entries()[1].size, 3);
    EXPECT_EQ(archive.readEntry("Document.xml"), "<Document/>");
    EXPECT_EQ(archive.readEntry("first/data.bin"), std::string("a\0b", 3));
    EXPECT_THROW(archive.addEntry("new", "data"), Base::RuntimeError);
}

TEST_F(ZipArchiveTest, ReadsLegacyEntryNameEncodings)
{
    auto legacy = streamArchive();
    for (auto offset = legacy.find("first/data.bin"); offset != std::string::npos;
         offset = legacy.find("first/data.bin", offset + 1)) {
        legacy[offset] = '\x82';  // CP437: é
    }
    std::istringstream cp437(legacy);
    EXPECT_EQ(ZipArchive(cp437).readEntry("\xc3\xa9irst/data.bin"), std::string("a\0b", 3));

    std::ostringstream bytes;
    {
        ZipArchive output(bytes, ZipArchive::Mode::Create);
        output.addEntry("\xc3\xa9.bin", "unflagged UTF-8");
        output.close();
    }
    auto data = bytes.str();
    const auto directory = tests::zipInteger(data, data.size() - 22 + 16, 4);
    data[7] &= ~0x08;  // Clear the UTF-8 flag in both headers.
    data[directory + 9] &= ~0x08;
    std::istringstream utf8(data);
    EXPECT_EQ(ZipArchive(utf8).readEntry("\xc3\xa9.bin"), "unflagged UTF-8");
}

TEST_F(ZipArchiveTest, ReadsEmbeddedStreamArchive)
{
    const std::string prefix = "non-ZIP prefix";
    const std::string suffix = "non-ZIP suffix";
    std::istringstream input(prefix + streamArchive() + suffix);
    ZipArchive archive(input, prefix.size(), suffix.size());
    EXPECT_EQ(archive.entries().size(), 3);
    EXPECT_EQ(archive.readEntry("Document.xml"), "<Document/>");
    EXPECT_EQ(archive.readEntry("second/data.bin"), "second");
}

TEST_F(ZipArchiveTest, MatchesBasenamesInArchiveOrder)
{
    std::istringstream input(streamArchive());
    ZipArchive archive(input);
    EXPECT_FALSE(archive.hasEntry("data.bin"));
    EXPECT_TRUE(archive.hasEntry("data.bin", ZipArchive::MatchPath::FileName));
    EXPECT_FALSE(archive.hasEntry("DATA.BIN", ZipArchive::MatchPath::FileName));
    EXPECT_EQ(archive.readEntry("data.bin", ZipArchive::MatchPath::FileName), std::string("a\0b", 3));
    std::ostringstream output;
    archive.readEntry("data.bin", output, ZipArchive::MatchPath::FileName);
    EXPECT_EQ(output.str(), std::string("a\0b", 3));
    auto entry = archive.openEntry("data.bin", ZipArchive::MatchPath::FileName);
    EXPECT_EQ(entry->get(), 'a');
    EXPECT_THROW(archive.openEntry("missing"), Base::FileException);
}

TEST_F(ZipArchiveTest, EntryStreamsSurviveCloseDiscardAndDestruction)
{
    const std::string data(200000, 'x');
    {
        ZipArchive output(path, ZipArchive::Mode::Create);
        output.addEntry("data", data);
        output.close();
    }
    std::unique_ptr<std::istream> afterClose;
    std::unique_ptr<std::istream> afterDiscard;
    std::unique_ptr<std::istream> afterDestruction;
    {
        ZipArchive archive(path);
        afterClose = archive.openEntry("data");
        archive.close();
        EXPECT_THROW(archive.openEntry("data"), Base::RuntimeError);
    }
    {
        ZipArchive archive(path);
        afterDiscard = archive.openEntry("data");
        archive.discard();
    }
    {
        ZipArchive archive(path);
        afterDestruction = archive.openEntry("data");
    }
    for (auto* entry : {afterClose.get(), afterDiscard.get(), afterDestruction.get()}) {
        std::string content(data.size(), '\0');
        entry->read(content.data(), static_cast<std::streamsize>(content.size()));
        EXPECT_EQ(content, data);
        EXPECT_EQ(entry->peek(), std::char_traits<char>::eof());
    }
}

TEST_F(ZipArchiveTest, InterleavesEntryStreamsFromBorrowedInput)
{
    const std::string first(200000, 'a');
    const std::string second(200000, 'b');
    {
        ZipArchive output(path, ZipArchive::Mode::Create);
        output.addEntry("first", first, false);
        output.addEntry("second", second, false);
        output.close();
    }
    Base::ifstream input(Base::FileInfo(path), std::ios::binary);
    ZipArchive archive(input);
    auto firstStream = archive.openEntry("first");
    auto secondStream = archive.openEntry("second");
    archive.close();
    std::string firstResult(first.size(), '\0');
    std::string secondResult(second.size(), '\0');
    constexpr std::size_t chunk = 10000;
    for (std::size_t offset = 0; offset < first.size(); offset += chunk) {
        firstStream->read(firstResult.data() + offset, chunk);
        secondStream->read(secondResult.data() + offset, chunk);
    }
    EXPECT_EQ(firstResult, first);
    EXPECT_EQ(secondResult, second);
}

TEST_F(ZipArchiveTest, RejectsInvalidStreamSources)
{
    std::istringstream invalid("not a ZIP archive");
    EXPECT_THROW(ZipArchive {invalid}, Base::FileException);
    std::istringstream empty;
    EXPECT_THROW(ZipArchive {empty}, Base::FileException);
    std::istringstream failed(streamArchive());
    failed.setstate(std::ios::failbit);
    EXPECT_THROW(ZipArchive {failed}, Base::FileException);
    std::istringstream offsets(streamArchive());
    const auto size = offsets.str().size();
    EXPECT_THROW(ZipArchive(offsets, size + 1), Base::ValueError);
    EXPECT_THROW(ZipArchive(offsets, 1, size), Base::ValueError);
    EXPECT_THROW(ZipArchive(offsets, 0, size + 1), Base::ValueError);
    EXPECT_THROW(ZipArchive(offsets, size), Base::FileException);

    class NonseekableBuffer: public std::streambuf
    {
    } buffer;
    std::istream nonseekable(&buffer);
    EXPECT_THROW(ZipArchive {nonseekable}, Base::FileException);
    std::istream throwing(&buffer);
    throwing.exceptions(std::ios::failbit | std::ios::badbit);
    EXPECT_THROW(ZipArchive {throwing}, Base::FileException);
}

TEST_F(ZipArchiveTest, ConvertsSourceReadExceptions)
{
    class ThrowingBuffer: public std::stringbuf
    {
    public:
        explicit ThrowingBuffer(const std::string& data)
            : std::stringbuf(data)
        {}
        bool fail {false};

    protected:
        std::streamsize xsgetn(char* data, std::streamsize count) override
        {
            if (fail) {
                throw std::runtime_error("read failed");
            }
            return std::stringbuf::xsgetn(data, count);
        }
    } buffer(streamArchive());
    std::istream input(&buffer);
    input.exceptions(std::ios::badbit);
    ZipArchive archive(input);
    buffer.fail = true;
    EXPECT_THROW(archive.readEntry("Document.xml"), Base::FileException);
}

TEST_F(ZipArchiveTest, WritesArchiveToOutputStream)
{
    const std::string data(200000, 'x');
    std::ostringstream bytes;
    {
        ZipArchive archive(bytes, ZipArchive::Mode::Create);
        archive.setCompressionLevel(9);
        archive.beginEntry("first", false) << "first entry";
        archive.beginEntry("large").write(data.data(), data.size());
        archive.endEntry();
        EXPECT_THROW(archive.entryStream(), Base::RuntimeError);
        archive.addEntry("last", "last entry");
        archive.close();
        archive.close();
    }
    std::istringstream input(bytes.str());
    ZipArchive archive(input);
    ASSERT_EQ(archive.entries().size(), 3);
    EXPECT_EQ(archive.entries()[0].name, "first");
    EXPECT_EQ(archive.entries()[1].name, "large");
    EXPECT_EQ(archive.entries()[2].name, "last");
    EXPECT_EQ(archive.readEntry("first"), "first entry");
    EXPECT_EQ(archive.readEntry("large"), data);
    EXPECT_EQ(archive.readEntry("last"), "last entry");
}

TEST_F(ZipArchiveTest, WritesLegacyCompatibleLocalHeaders)
{
    for (const int level : {-1, 0, 1, 2, 3, 7, 9}) {
        SCOPED_TRACE(level);
        std::ostringstream bytes;
        {
            ZipArchive archive(bytes, ZipArchive::Mode::Create);
            archive.setCompressionLevel(level);
            archive.addEntry("buffered", "buffered payload");
            archive.beginEntry("streamed") << "first" << std::endl << "second" << std::flush;
            archive.beginEntry("empty");
            archive.addEntry("empty-buffered", {});
            archive.addEntry("directory/", {});
            archive.close();
        }
        const auto data = bytes.str();
        const auto end = data.rfind(std::string("PK\005\006", 4));
        ASSERT_NE(end, std::string::npos);
        const auto directory = tests::zipInteger(data, end + 16, 4);
        std::size_t central = directory;
        std::size_t local = 0;
        for (int entry = 0; entry < 5; ++entry) {
            ASSERT_EQ(tests::zipInteger(data, central, 4), 0x02014b50U);
            ASSERT_EQ(tests::zipInteger(data, local, 4), 0x04034b50U);
            EXPECT_EQ(tests::zipInteger(data, central + 42, 4), local);
            EXPECT_EQ(tests::zipInteger(data, local + 6, 2) & 0x0eU, 0);
            EXPECT_EQ(tests::zipInteger(data, central + 8, 2) & 0x0eU, 0);
            // Legacy readers use these fields to advance to the next entry.
            for (const auto offset : {0, 4, 8}) {
                EXPECT_EQ(
                    tests::zipInteger(data, local + 14 + offset, 4),
                    tests::zipInteger(data, central + 16 + offset, 4)
                );
            }
            local += 30 + tests::zipInteger(data, local + 26, 2)
                + tests::zipInteger(data, local + 28, 2) + tests::zipInteger(data, central + 20, 4);
            central += 46 + tests::zipInteger(data, central + 28, 2)
                + tests::zipInteger(data, central + 30, 2) + tests::zipInteger(data, central + 32, 2);
        }
        EXPECT_EQ(local, directory);
        std::istringstream input(data);
        EXPECT_EQ(ZipArchive(input).readEntry("streamed"), "first\nsecond");
    }
}

TEST_F(ZipArchiveTest, WritesArchiveAtCurrentOutputPosition)
{
    std::ostringstream bytes;
    bytes << "prefix";
    {
        ZipArchive archive(bytes, ZipArchive::Mode::Create);
        archive.beginEntry("data") << "payload";
        archive.endEntry();
        EXPECT_EQ(tests::zipInteger(bytes.str(), 6 + 22, 4), 7);
        archive.close();
    }
    bytes << "suffix";
    std::istringstream input(bytes.str());
    EXPECT_EQ(ZipArchive(input, 6, 6).readEntry("data"), "payload");
}

TEST_F(ZipArchiveTest, OpensEntryWithoutScanningPrecedingHeaders)
{
    std::ostringstream bytes;
    {
        ZipArchive archive(bytes, ZipArchive::Mode::Create);
        archive.addEntry("first", std::string(200000, 'x'), false);
        archive.addEntry("last", "payload");
        archive.close();
    }
    class GuardedBuffer: public std::stringbuf
    {
    public:
        using std::stringbuf::stringbuf;
        bool guard {false};

    protected:
        std::streamsize xsgetn(char* data, std::streamsize count) override
        {
            if (guard && pubseekoff(0, std::ios::cur, std::ios::in) < 30) {
                throw std::runtime_error("Preceding local header was scanned");
            }
            return std::stringbuf::xsgetn(data, count);
        }
    } buffer(bytes.str());
    std::istream input(&buffer);
    input.exceptions(std::ios::badbit);
    ZipArchive archive(input);
    buffer.guard = true;
    EXPECT_EQ(archive.readEntry("last"), "payload");
}

TEST_F(ZipArchiveTest, DiscardsStreamedEntries)
{
    create();
    {
        ZipArchive archive(path, ZipArchive::Mode::Create);
        archive.beginEntry("replacement") << "not committed";
    }
    EXPECT_EQ(ZipArchive(path).readEntry("Document.xml"), "<Document/>");
    std::ostringstream output;
    {
        ZipArchive archive(output, ZipArchive::Mode::Create);
        archive.beginEntry("data") << "discarded";
        archive.discard();
    }
    // Sequential output cannot be rolled back, but discard must not finalize it.
    const auto discarded = output.str();
    EXPECT_FALSE(discarded.empty());
    EXPECT_EQ(discarded.find(std::string("PK\005\006", 4)), std::string::npos);
}

TEST_F(ZipArchiveTest, ReportsStreamedEntryAndOutputFailures)
{
    {
        ZipArchive archive(path, ZipArchive::Mode::Create);
        auto& entry = archive.beginEntry("data");
        entry.exceptions(std::ios::goodbit);
        entry.setstate(std::ios::badbit);
        EXPECT_THROW(archive.close(), Base::FileException);
        archive.discard();
    }
    std::ostringstream output;
    ZipArchive archive(output, ZipArchive::Mode::Create);
    archive.beginEntry("data") << "data";
    output.setstate(std::ios::badbit);
    EXPECT_THROW(archive.close(), Base::FileException);
    EXPECT_NO_THROW(archive.close());
}

TEST_F(ZipArchiveTest, BidirectionalStreamsHaveUnambiguousModes)
{
    std::stringstream bytes;
    {
        ZipArchive output(bytes, ZipArchive::Mode::Create);
        output.addEntry("data", "data");
        output.close();
    }
    ZipArchive input(bytes);
    EXPECT_EQ(input.readEntry("data"), "data");
    EXPECT_THROW(ZipArchive(bytes, ZipArchive::Mode::ReadOnly), Base::ValueError);
}

TEST_F(ZipArchiveTest, WritesDirectlyToNonseekableOutput)
{
    class NonseekableBuffer: public std::stringbuf
    {
        pos_type seekoff(off_type, std::ios::seekdir, std::ios::openmode) override
        {
            return pos_type(off_type(-1));
        }
        pos_type seekpos(pos_type, std::ios::openmode) override
        {
            return pos_type(off_type(-1));
        }
    } buffer;
    std::ostream output(&buffer);
    ZipArchive archive(output, ZipArchive::Mode::Create);
    archive.beginEntry("data") << "streamed directly";
    EXPECT_FALSE(buffer.str().empty());
    archive.close();

    std::istringstream input(buffer.str());
    EXPECT_EQ(ZipArchive(input).readEntry("data"), "streamed directly");
}

TEST_F(ZipArchiveTest, FailedSavePreservesDestination)
{
    create();
    ZipArchive archive(path, ZipArchive::Mode::Create);
    auto& output = archive.beginEntry("replacement");
    output << "incomplete";
    output.exceptions(std::ios::goodbit);
    output.setstate(std::ios::badbit);
    EXPECT_THROW(archive.close(), Base::FileException);
    EXPECT_NO_THROW(archive.close());
    EXPECT_EQ(ZipArchive(path).readEntry("Document.xml"), "<Document/>");
}

TEST_F(ZipArchiveTest, CompressionLevelIsArchiveWide)
{
    ZipArchive archive(path, ZipArchive::Mode::Create);
    archive.setCompressionLevel(0);
    archive.addEntry("data", "uncompressed");
    EXPECT_THROW(archive.setCompressionLevel(9), Base::RuntimeError);
    archive.close();

    Base::ifstream input(Base::FileInfo(path), std::ios::binary);
    const std::string bytes(std::istreambuf_iterator<char>(input), {});
    EXPECT_EQ(tests::zipInteger(bytes, 8, 2), 0);
    EXPECT_EQ(ZipArchive(path).readEntry("data"), "uncompressed");
}

TEST_F(ZipArchiveTest, MissingSourceDoesNotWriteEntry)
{
    ZipArchive archive(path, ZipArchive::Mode::Create);
    EXPECT_THROW(archive.addFile("missing", path + ".missing"), Base::FileException);
    archive.addEntry("data", "present");
    archive.close();
    EXPECT_EQ(ZipArchive(path).entries().size(), 1);
    EXPECT_EQ(ZipArchive(path).readEntry("data"), "present");
}

TEST_F(ZipArchiveTest, RejectsArchiveWithoutCentralDirectory)
{
    std::ostringstream bytes;
    {
        ZipArchive output(bytes, ZipArchive::Mode::Create);
        output.addEntry("data", "payload");
        output.close();
    }
    const auto content = bytes.str();
    const auto end = content.rfind(std::string("PK\005\006", 4));
    ASSERT_NE(end, std::string::npos);
    const auto directory = tests::zipInteger(content, end + 16, 4);
    std::istringstream input(content.substr(0, directory));
    EXPECT_THROW(ZipArchive {input}, Base::FileException);
}

TEST_F(ZipArchiveTest, CompressionOptionFlagsAreNotDataDescriptors)
{
    std::ostringstream bytes;
    {
        ZipArchive output(bytes, ZipArchive::Mode::Create);
        output.addEntry("payload", "compression flag regression");
        output.close();
    }
    for (unsigned char flags : {0x02, 0x04, 0x06}) {
        std::istringstream input(tests::zipWithFlags(bytes.str(), flags));
        ZipArchive archive(input);
        EXPECT_EQ(archive.readEntry("payload"), "compression flag regression");
    }
}

TEST_F(ZipArchiveTest, ReadsTrailingDataDescriptorWithUnknownLocalSizes)
{
    std::ostringstream bytes;
    {
        ZipArchive output(bytes, ZipArchive::Mode::Create);
        output.addEntry("payload", "descriptor regression");
        output.close();
    }
    std::istringstream input(tests::zipWithFlags(bytes.str(), 0x08, true));
    ZipArchive archive(input);
    ASSERT_EQ(archive.entries().size(), 1);
    EXPECT_EQ(archive.entries().front().size, 21);
    EXPECT_EQ(archive.readEntry("payload"), "descriptor regression");
}

TEST_F(ZipArchiveTest, EmptyEntriesHaveValidCompressedRepresentation)
{
    {
        ZipArchive output(path, ZipArchive::Mode::Create);
        output.addEntry("buffered", {});
        output.beginEntry("streamed");
        output.close();
    }
    Base::ifstream input {Base::FileInfo(path), std::ios::in | std::ios::binary};
    const std::string bytes(std::istreambuf_iterator<char>(input), {});
    // Check both entry APIs, including the initially unknown-size streamed entry.
    const auto end = bytes.rfind(std::string("PK\005\006", 4));
    ASSERT_NE(end, std::string::npos);
    std::size_t offset = tests::zipInteger(bytes, end + 16, 4);
    for (const auto* name : {"buffered", "streamed"}) {
        EXPECT_EQ(tests::zipInteger(bytes, offset, 4), 0x02014b50U);
        const auto method = tests::zipInteger(bytes, offset + 10, 2);
        const auto compressedSize = tests::zipInteger(bytes, offset + 20, 4);
        EXPECT_EQ(tests::zipInteger(bytes, offset + 24, 4), 0);
        EXPECT_TRUE((method == 0 && compressedSize == 0) || (method == 8 && compressedSize >= 2));
        offset += 46 + tests::zipInteger(bytes, offset + 28, 2)
            + tests::zipInteger(bytes, offset + 30, 2) + tests::zipInteger(bytes, offset + 32, 2);
        EXPECT_TRUE(ZipArchive(path).readEntry(name).empty());
    }
}
