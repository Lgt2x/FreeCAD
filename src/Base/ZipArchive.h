// SPDX-License-Identifier: LGPL-2.1-or-later
// SPDX-FileNotice: Part of the FreeCAD project.

#pragma once

#include <cstdint>
#include <iosfwd>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <FCGlobal.h>

namespace Base
{

/**
 * ZIP archive with no dependency on a particular ZIP library in its public API.
 *
 * Paths and entry names are UTF-8. Entry lookup is case-sensitive.
 * No paths are extracted to the filesystem by this class.
 *
 * Writable archives must be explicitly close()d to commit changes and report write errors.
 * File-backed archives are replaced only on close(); destruction discards the replacement.
 * Output streams are written directly and cannot be rolled back. Entry enumeration and content
 * reads require ReadOnly mode; reopen the archive after committing to read new content.
 *
 * Archive/I/O failures throw Base::FileException, invalid arguments throw Base::ValueError,
 * and operations on closed archives or in the wrong mode throw Base::RuntimeError.
 */
class BaseExport ZipArchive
{
public:
    enum class Mode
    {
        ReadOnly,
        Create  ///< Create or replace an archive.
    };

    enum class MatchPath
    {
        FullPath,
        FileName  ///< Match a basename, returning the first matching entry in archive order.
    };

    struct Entry
    {
        std::string name;
        std::uint64_t size;  ///< Uncompressed size in bytes.
        bool isDirectory;
    };

    explicit ZipArchive(const std::string& path, Mode mode = Mode::ReadOnly);
    /**
     * Open a read-only archive in a seekable input stream, without buffering the archive.
     * startOffset skips bytes from the beginning; endOffset excludes bytes from the end.
     * Offsets are relative to the whole stream, not its current position.
     *
     * The caller owns the stream and must keep it alive and unchanged until this archive and
     * all entry streams are closed. Do not access it concurrently. Its position is not preserved.
     */
    explicit ZipArchive(std::istream& input, std::uint64_t startOffset = 0, std::uint64_t endOffset = 0);
    /// Create an archive on a borrowed output stream. Mode must be Create.
    /// Writes directly; the output must remain alive until close() or destruction.
    /// Seekable outputs backfill local headers for legacy readers. Nonseekable outputs
    /// use data descriptors and require a reader supporting that ZIP feature.
    ZipArchive(std::ostream& output, Mode mode);
    ~ZipArchive();

    ZipArchive(const ZipArchive&) = delete;
    ZipArchive& operator=(const ZipArchive&) = delete;
    ZipArchive(ZipArchive&&) = delete;
    ZipArchive& operator=(ZipArchive&&) = delete;

    /// Entries in archive order. ReadOnly mode only.
    /// The reference remains valid until destruction.
    const std::vector<Entry>& entries() const;
    bool hasEntry(const std::string& name, MatchPath match = MatchPath::FullPath) const;

    /**
     * Open an entry as a buffered, sequential input stream. ReadOnly mode only.
     * The stream retains the archive resources, even after close(), discard(), or destruction
     * of this ZipArchive. Reading failures throw Base::FileException (badbit exceptions enabled).
     * Multiple entry streams may be read interleaved, but not concurrently.
     * Each stream opens a separate reader at the indexed entry position.
     * Missing entries throw Base::FileException; use hasEntry() for optional entries.
     */
    std::unique_ptr<std::istream> openEntry(
        const std::string& name,
        MatchPath match = MatchPath::FullPath
    ) const;

    /// Copy an entry to an output stream with bounded intermediate memory. ReadOnly mode only.
    void readEntry(
        const std::string& name,
        std::ostream& output,
        MatchPath match = MatchPath::FullPath
    ) const;
    /// Convenience overload for small entries; buffers the complete uncompressed entry.
    std::string readEntry(const std::string& name, MatchPath match = MatchPath::FullPath) const;

    /// Archive-wide compression level: -1 for default, 0 to store, 1..9 for deflate.
    /// Must be set before the first entry is written.
    void setCompressionLevel(int level);
    /// Set the archive comment before close(). At most 65535 bytes, without NUL bytes.
    void setComment(const std::string& comment);

    /**
     * Write an entry immediately. Names must be unique within the archive.
     * Set compress to false to store this entry without compression.
     */
    void addEntry(const std::string& name, std::string_view data, bool compress = true);
    /// Write a file immediately, without buffering it. The file need not remain alive afterwards.
    void addFile(const std::string& name, const std::string& path, bool compress = true);

    /// Start a directly streamed entry, finalizing any previous entry. Create mode only.
    std::ostream& beginEntry(const std::string& name, bool compress = true);
    /// Current entry output. Its reference is valid only until the next beginEntry/endEntry/close.
    std::ostream& entryStream();
    const std::ostream& entryStream() const;
    void endEntry();

    /// Finish and close. Idempotent. Failure closes the archive without replacing the file.
    /// Borrowed output streams may contain incomplete data after failure or discard().
    void close();
    /// Close without committing. Idempotent and non-throwing.
    void discard() noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace Base
