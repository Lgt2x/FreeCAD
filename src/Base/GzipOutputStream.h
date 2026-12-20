// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <memory>
#include <ostream>

#include <FCGlobal.h>

namespace Base
{

/**
 * Incrementally compress GZIP data to a borrowed output stream using bounded memory.
 * The destination must outlive this stream. close() must be called to finish the GZIP
 * member and report errors; destruction only releases resources, without finalizing.
 * Compression levels are -1 (zlib default), or 0..9.
 * Write/flush/close failures throw Base::FileException (badbit exceptions enabled).
 */
class BaseExport GzipOutputStream: public std::ostream
{
public:
    explicit GzipOutputStream(std::ostream& output, int compressionLevel = -1);
    ~GzipOutputStream() override;

    GzipOutputStream(const GzipOutputStream&) = delete;
    GzipOutputStream& operator=(const GzipOutputStream&) = delete;
    GzipOutputStream(GzipOutputStream&&) = delete;
    GzipOutputStream& operator=(GzipOutputStream&&) = delete;

    /// Finish the member and flush (but do not close) the destination. Idempotent on success.
    void close();

private:
    class Buffer;
    std::unique_ptr<Buffer> buffer;
};

}  // namespace Base
