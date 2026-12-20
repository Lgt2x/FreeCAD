// SPDX-License-Identifier: LGPL-2.1-or-later

#include <gtest/gtest.h>

#include <Base/Exception.h>
#include <Base/GzipOutputStream.h>

#include <random>
#include <sstream>
#include <streambuf>
#include <string>
#include <vector>
#include <zlib.h>

namespace
{

std::string inflateGzip(const std::string& bytes, std::size_t expectedSize)
{
    z_stream stream {};
    if (inflateInit2(&stream, MAX_WBITS + 16) != Z_OK) {
        throw std::runtime_error("Cannot initialize GZIP test decoder");
    }
    struct End
    {
        z_stream* stream;
        ~End()
        {
            inflateEnd(stream);
        }
    } end {&stream};
    std::vector<char> decoded(expectedSize + 1);
    stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(bytes.data()));
    stream.avail_in = static_cast<uInt>(bytes.size());
    stream.next_out = reinterpret_cast<Bytef*>(decoded.data());
    stream.avail_out = static_cast<uInt>(decoded.size());
    EXPECT_EQ(inflate(&stream, Z_FINISH), Z_STREAM_END);  // Checks the trailer's CRC and size.
    EXPECT_EQ(stream.avail_in, 0);
    EXPECT_EQ(stream.total_out, expectedSize);
    return {decoded.data(), stream.total_out};
}

}  // namespace

TEST(GzipOutputStreamTest, RoundTripsEmptySmallAndBufferBoundaryPayloads)
{
    std::mt19937 generator(12345);
    for (const int level : {-1, 0, 1, 9}) {
        for (const std::size_t size : {0, 1, 11, 65535, 65536, 65537, 300000}) {
            SCOPED_TRACE(::testing::Message() << "level=" << level << " size=" << size);
            std::string data(size, '\0');
            for (auto& byte : data) {
                byte = static_cast<char>(generator());
            }
            std::ostringstream bytes;
            Base::GzipOutputStream output(bytes, level);
            output.write(data.data(), data.size());
            output.close();
            const auto compressed = bytes.str();
            output.close();
            EXPECT_EQ(bytes.str(), compressed);
            EXPECT_EQ(inflateGzip(compressed, size), data);
            EXPECT_TRUE(bytes.good());  // The destination is still open.
        }
    }
}

TEST(GzipOutputStreamTest, SupportsFormattingAndRepeatedFlushes)
{
    std::ostringstream bytes;
    Base::GzipOutputStream output(bytes);
    output << std::flush << std::flush;
    output << "first" << std::endl << std::flush;
    EXPECT_FALSE(bytes.str().empty());
    output << "second " << 42;
    output.close();
    EXPECT_EQ(inflateGzip(bytes.str(), 15), "first\nsecond 42");
    EXPECT_THROW(output << 'x', Base::FileException);
}

TEST(GzipOutputStreamTest, ReportsDestinationWriteAndFlushFailures)
{
    class FailingBuffer: public std::streambuf
    {
    public:
        bool failWrites = false;
        bool failFlush = false;
        bool throwWrites = false;

    protected:
        std::streamsize xsputn(const char*, std::streamsize count) override
        {
            if (throwWrites) {
                throw std::ios_base::failure("test failure");
            }
            return failWrites ? 0 : count;
        }
        int sync() override
        {
            return failFlush ? -1 : 0;
        }
    };
    for (const int failure : {0, 1, 2}) {
        FailingBuffer buffer;
        buffer.failWrites = failure == 0;
        buffer.failFlush = failure == 1;
        buffer.throwWrites = failure == 2;
        std::ostream destination(&buffer);
        destination.exceptions(std::ios::badbit);
        Base::GzipOutputStream output(destination);
        output << "payload";
        EXPECT_THROW(output.close(), Base::FileException);
        EXPECT_THROW(output.close(), Base::FileException);
    }
}

TEST(GzipOutputStreamTest, ReportsFailuresDuringStreamingAndRejectsBadLevels)
{
    std::ostringstream destination;
    EXPECT_THROW(Base::GzipOutputStream(destination, -2), Base::ValueError);
    EXPECT_THROW(Base::GzipOutputStream(destination, 10), Base::ValueError);
    Base::GzipOutputStream output(destination);
    destination.setstate(std::ios::badbit);
    EXPECT_THROW(output << std::string(200000, 'x'), Base::FileException);
    EXPECT_THROW(output.close(), Base::FileException);
}
