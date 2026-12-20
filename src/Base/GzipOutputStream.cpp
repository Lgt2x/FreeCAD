// SPDX-License-Identifier: LGPL-2.1-or-later

#include "GzipOutputStream.h"

#include <array>
#include <streambuf>
#include <zlib.h>

#include "Exception.h"

namespace Base
{

class GzipOutputStream::Buffer: public std::streambuf
{
public:
    Buffer(std::ostream& output, int compressionLevel)
        : output(output)
    {
        if (compressionLevel < -1 || compressionLevel > 9) {
            throw ValueError("GZIP compression level must be -1 or between 0 and 9");
        }
        // Adding 16 to windowBits requests a GZIP header/trailer, including CRC and size.
        if (deflateInit2(&stream, compressionLevel, Z_DEFLATED, MAX_WBITS + 16, 8, Z_DEFAULT_STRATEGY)
            != Z_OK) {
            throw FileException("Cannot initialize GZIP compression");
        }
        setp(input.data(), input.data() + input.size());
    }

    ~Buffer() override
    {
        deflateEnd(&stream);
    }

    void close()
    {
        if (closed) {
            return;
        }
        compress(Z_FINISH);
        flushOutput();
        closed = true;
        setp(nullptr, nullptr);
    }

protected:
    int_type overflow(int_type value) override
    {
        if (closed) {
            throw FileException("Cannot write to a closed GZIP stream");
        }
        compress(Z_NO_FLUSH);
        if (!traits_type::eq_int_type(value, traits_type::eof())) {
            *pptr() = traits_type::to_char_type(value);
            pbump(1);
        }
        return traits_type::not_eof(value);
    }

    int sync() override
    {
        if (closed) {
            throw FileException("Cannot flush a closed GZIP stream");
        }
        // Avoid repeated empty Z_SYNC_FLUSH calls, which can return Z_BUF_ERROR.
        if (pptr() != pbase()) {
            compress(Z_SYNC_FLUSH);
        }
        flushOutput();
        return 0;
    }

private:
    void compress(int flush)
    {
        if (failed) {
            throw FileException("GZIP stream has failed");
        }
        // Latch failures, including exceptions raised by the borrowed output stream.
        failed = true;
        stream.next_in = reinterpret_cast<Bytef*>(pbase());
        stream.avail_in = static_cast<uInt>(pptr() - pbase());
        int result;
        do {
            stream.next_out = reinterpret_cast<Bytef*>(compressed.data());
            stream.avail_out = static_cast<uInt>(compressed.size());
            result = deflate(&stream, flush);
            // If the previous call filled the output exactly, probing for remaining data
            // may report no progress. This is completion, not a compression failure.
            if (result == Z_BUF_ERROR && flush != Z_FINISH && stream.avail_in == 0
                && stream.avail_out == compressed.size()) {
                break;
            }
            if (result != Z_OK && result != Z_STREAM_END) {
                throw FileException("Cannot compress GZIP data");
            }
            try {
                output.write(compressed.data(), compressed.size() - stream.avail_out);
            }
            catch (const std::ios_base::failure&) {
                throw FileException("Cannot write GZIP data");
            }
            if (!output) {
                throw FileException("Cannot write GZIP data");
            }
        } while (result != Z_STREAM_END
                 && (stream.avail_in != 0 || stream.avail_out == 0 || flush == Z_FINISH));
        setp(input.data(), input.data() + input.size());
        failed = false;
    }

    void flushOutput()
    {
        failed = true;
        try {
            output.flush();
        }
        catch (const std::ios_base::failure&) {
            throw FileException("Cannot flush GZIP output");
        }
        if (!output) {
            throw FileException("Cannot flush GZIP output");
        }
        failed = false;
    }

    std::ostream& output;
    z_stream stream {};
    std::array<char, 65536> input;
    std::array<char, 65536> compressed;
    bool closed = false;
    bool failed = false;
};

GzipOutputStream::GzipOutputStream(std::ostream& output, int compressionLevel)
    : std::ostream(nullptr)
    , buffer(std::make_unique<Buffer>(output, compressionLevel))
{
    rdbuf(buffer.get());
    exceptions(std::ios::badbit);
}

GzipOutputStream::~GzipOutputStream() = default;

void GzipOutputStream::close()
{
    if (!good()) {
        throw FileException("Cannot finalize a failed GZIP stream");
    }
    buffer->close();
}

}  // namespace Base
