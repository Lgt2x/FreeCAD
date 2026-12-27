// SPDX-License-Identifier: LGPL-2.1-or-later
// SPDX-FileNotice: Part of the FreeCAD project.

#include "ZipArchive.h"

#include <algorithm>
#include <array>
#include <ctime>
#include <istream>
#include <limits>
#include <new>
#include <ostream>
#include <set>
#include <sstream>
#include <type_traits>
#include <unordered_map>
#include <utility>

#include <QSaveFile>
#include <QString>
#include <mz.h>
#include <mz_strm.h>
#include <mz_zip.h>
#include <unicode/ucnv.h>

#include "Exception.h"
#include "Stream.h"

namespace Base
{
namespace
{
void check(int32_t status, std::string_view operation)
{
    if (status != MZ_OK) {
        throw FileException(
            std::string(operation) + " (minizip-ng error " + std::to_string(status) + ")"
        );
    }
}

void checkName(const std::string& name)
{
    if (name.empty() || name.find('\0') != std::string::npos) {
        throw ValueError("ZIP entry names and paths must be nonempty and contain no NUL bytes");
    }
}

std::string entryName(const mz_zip_file& entry)
{
    std::string name(entry.filename, entry.filename_size);
    if (name.empty() || name.find('\0') != std::string::npos) {
        throw FileException("Invalid ZIP entry name");
    }
    // Older FreeCAD writers used UTF-8 without its flag. Otherwise ZIP defaults
    // to CP437; expose both encodings as UTF-8 without changing the thread locale.
    if (!(entry.flag & MZ_ZIP_FLAG_UTF8)
        && QString::fromUtf8(name.data(), name.size()).toUtf8().toStdString() != name) {
        std::string utf8(name.size() * 3, '\0');
        UErrorCode status = U_ZERO_ERROR;
        const auto size
            = ucnv_convert("UTF-8", "ibm-437", utf8.data(), utf8.size(), name.data(), name.size(), &status);
        if (U_FAILURE(status)) {
            throw FileException("Cannot decode ZIP entry name");
        }
        utf8.resize(size);
        return utf8;
    }
    return name;
}

// Entry readers share the input's lifetime, but keep independent logical cursors.
struct Input
{
    explicit Input(const std::string& path)
        : owned(std::make_unique<Base::ifstream>(FileInfo(path), std::ios::binary))
        , stream(*owned)
    {
        initialize(0, 0);
    }

    Input(std::istream& stream, std::uint64_t startOffset, std::uint64_t endOffset)
        : stream(stream)
    {
        initialize(startOffset, endOffset);
    }

    void initialize(std::uint64_t startOffset, std::uint64_t endOffset)
    {
        try {
            if (!stream) {
                throw FileException("Cannot read ZIP input stream");
            }
            stream.seekg(0, std::ios::end);
            const auto end = stream.tellg();
            if (!stream || end == std::istream::pos_type(-1)) {
                throw FileException("ZIP input stream must be seekable");
            }
            const auto length = static_cast<std::streamoff>(end);
            if (length < 0 || startOffset > static_cast<std::uint64_t>(length)
                || endOffset > static_cast<std::uint64_t>(length) - startOffset) {
                throw ValueError("ZIP stream offsets are outside the input stream");
            }
            start = static_cast<std::streamoff>(startOffset);
            size = length - start - static_cast<std::streamoff>(endOffset);
        }
        catch (const std::ios_base::failure&) {
            throw FileException("Cannot seek ZIP input stream");
        }
    }

    std::unique_ptr<Base::ifstream> owned;
    std::istream& stream;
    std::streamoff start {0};
    std::streamoff size {0};
    std::streamoff cursor {-1};
};

// The first member is minizip-ng's public stream interface. No C++ exception may
// escape a callback; latch errors because some library cleanup calls ignore them.
struct Stream
{
    template<typename Function>
    static int32_t invoke(void* context, int32_t error, Function function) noexcept
    {
        auto& self = *static_cast<Stream*>(context);
        if (!self.active || self.status != MZ_OK) {
            return error;
        }
        try {
            const auto result = function(self);
            if (result < 0) {
                self.status = result;
            }
            return result;
        }
        catch (...) {
            if (self.input) {
                self.input->cursor = -1;
            }
            self.status = error;
            return error;
        }
    }

    static mz_stream_vtbl callbacks;
    mz_stream base {&callbacks, nullptr};
    Input* input {nullptr};
    QSaveFile* file {nullptr};
    std::ostream* output {nullptr};
    std::streamoff outputStart {0};
    int64_t position {0};
    int64_t length {0};
    int32_t status {MZ_OK};
    bool seekable {true};
    bool active {true};
};

static_assert(std::is_standard_layout_v<Stream>);

mz_stream_vtbl Stream::callbacks {
    .open = nullptr,
    .is_open = [](void* context) -> int32_t {
        return static_cast<Stream*>(context)->active ? MZ_OK : MZ_OPEN_ERROR;
    },
    .read = [](void* context, void* data, int32_t size) -> int32_t {
        return invoke(context, MZ_READ_ERROR, [=](Stream& self) -> int32_t {
            if (!self.input || size < 0) {
                return MZ_READ_ERROR;
            }
            const auto count = static_cast<int32_t>(
                std::min<int64_t>(size, self.length - self.position)
            );
            if (count == 0) {
                return 0;
            }
            auto& input = *self.input;
            const auto offset = input.start + self.position;
            if (input.cursor != offset) {
                input.stream.clear();
                input.stream.seekg(offset, std::ios::beg);
            }
            input.stream.read(static_cast<char*>(data), count);
            if (!input.stream) {
                input.cursor = -1;
                return MZ_READ_ERROR;
            }
            self.position += count;
            input.cursor = offset + count;
            return count;
        });
    },
    .write = [](void* context, const void* data, int32_t size) -> int32_t {
        return invoke(context, MZ_WRITE_ERROR, [=](Stream& self) -> int32_t {
            if (size < 0 || self.position > std::numeric_limits<int64_t>::max() - size) {
                return MZ_WRITE_ERROR;
            }
            if (self.file) {
                if (self.file->write(static_cast<const char*>(data), size) != size) {
                    return MZ_WRITE_ERROR;
                }
            }
            else if (self.output) {
                self.output->write(static_cast<const char*>(data), size);
                if (!*self.output) {
                    return MZ_WRITE_ERROR;
                }
            }
            else {
                return MZ_WRITE_ERROR;
            }
            self.position += size;
            self.length = std::max(self.length, self.position);
            return size;
        });
    },
    .tell = [](void* context) -> int64_t {
        const auto& self = *static_cast<Stream*>(context);
        return self.active && self.status == MZ_OK ? self.position : MZ_TELL_ERROR;
    },
    .seek = [](void* context, int64_t offset, int32_t origin) -> int32_t {
        return invoke(context, MZ_SEEK_ERROR, [=](Stream& self) -> int32_t {
            int64_t base = 0;
            switch (origin) {
                case MZ_SEEK_SET:
                    break;
                case MZ_SEEK_CUR:
                    base = self.position;
                    break;
                case MZ_SEEK_END:
                    base = self.length;
                    break;
                default:
                    return MZ_SEEK_ERROR;
            }
            if (offset < -base || offset > self.length - base) {
                return MZ_SEEK_ERROR;
            }
            const auto position = base + offset;
            if (position == self.position) {
                return MZ_OK;
            }
            if (self.file) {
                if (!self.file->seek(position)) {
                    return MZ_SEEK_ERROR;
                }
            }
            else if (self.output) {
                if (!self.seekable) {
                    return MZ_SEEK_ERROR;
                }
                self.output->seekp(self.outputStart + position, std::ios::beg);
                if (!*self.output) {
                    return MZ_SEEK_ERROR;
                }
            }
            self.position = position;
            return MZ_OK;
        });
    },
    .close = nullptr,
    .error = [](void* context) -> int32_t { return static_cast<Stream*>(context)->status; },
    .create = nullptr,
    .destroy = nullptr,
    .get_prop_int64 = nullptr,
    .set_prop_int64 = nullptr,
};

class Archive
{
public:
    Archive()
        : handle(mz_zip_create())
    {
        if (!handle) {
            throw std::bad_alloc();
        }
    }

    ~Archive()
    {
        // Free compressors and metadata without finishing a discarded archive
        // or accessing a borrowed output stream during destruction.
        stream.active = false;
        if (opened) {
            mz_zip_close(handle);
        }
        mz_zip_delete(&handle);
    }

    Archive(const Archive&) = delete;
    Archive& operator=(const Archive&) = delete;

    void open(int32_t mode)
    {
        opened = true;
        check(mz_zip_open(handle, &stream, mode), "Cannot open ZIP archive");
    }

    void close()
    {
        const auto status = mz_zip_close(handle);
        opened = false;
        check(status, "Cannot close ZIP archive");
        check(stream.status, "Cannot write ZIP output");
    }

    Stream stream;
    void* handle;

private:
    bool opened {false};
};

class EntryBuffer: public std::streambuf
{
public:
    EntryBuffer(std::shared_ptr<Input> input, int64_t position, std::uint64_t size)
        : input(std::move(input))
        , remaining(size)
    {
        archive.stream.length = this->input->size;
        archive.stream.input = this->input.get();
        archive.open(MZ_OPEN_MODE_READ);
        check(mz_zip_goto_entry(archive.handle, position), "Cannot locate ZIP entry");
        check(mz_zip_entry_read_open(archive.handle, 0, nullptr), "Cannot open ZIP entry");
    }

protected:
    int_type underflow() override
    {
        if (gptr() != egptr()) {
            return traits_type::to_int_type(*gptr());
        }
        if (finished) {
            return traits_type::eof();
        }
        const auto count = mz_zip_entry_read(archive.handle, buffer.data(), buffer.size());
        if (count < 0 || static_cast<std::uint64_t>(count) > remaining) {
            check(count < 0 ? count : MZ_DATA_ERROR, "Cannot read ZIP entry");
        }
        remaining -= count;
        if (remaining == 0) {
            check(mz_zip_entry_close(archive.handle), "Cannot verify ZIP entry checksum");
            finished = true;
        }
        if (count == 0) {
            if (remaining != 0) {
                throw FileException("Truncated ZIP entry");
            }
            return traits_type::eof();
        }
        setg(buffer.data(), buffer.data(), buffer.data() + count);
        return traits_type::to_int_type(*gptr());
    }

private:
    std::shared_ptr<Input> input;
    Archive archive;
    std::uint64_t remaining;
    bool finished {false};
    std::array<char, 65536> buffer;
};

class EntryStream: public std::istream
{
public:
    EntryStream(std::shared_ptr<Input> input, int64_t position, std::uint64_t size)
        : std::istream(nullptr)
        , buffer(std::move(input), position, size)
    {
        rdbuf(&buffer);
        exceptions(std::ios::badbit);
    }

private:
    EntryBuffer buffer;
};

class OutputBuffer: public std::streambuf
{
public:
    explicit OutputBuffer(void* handle)
        : handle(handle)
    {
        setp(buffer.data(), buffer.data() + buffer.size());
    }

    std::uint64_t written {0};

protected:
    int sync() override
    {
        const auto size = static_cast<int32_t>(pptr() - pbase());
        if (size != 0) {
            const auto count = mz_zip_entry_write(handle, pbase(), size);
            if (count != size) {
                check(count < 0 ? count : MZ_WRITE_ERROR, "Cannot write ZIP entry");
            }
            written += size;
            pbump(-size);
        }
        return 0;
    }

    int_type overflow(int_type value) override
    {
        sync();
        if (!traits_type::eq_int_type(value, traits_type::eof())) {
            *pptr() = traits_type::to_char_type(value);
            pbump(1);
        }
        return traits_type::not_eof(value);
    }

private:
    void* handle;
    std::array<char, 65536> buffer;
};
}  // namespace

class ZipArchive::Impl
{
public:
    explicit Impl(std::shared_ptr<Input> input)
        : input(std::move(input))
    {
        Archive archive;
        archive.stream.input = this->input.get();
        archive.stream.length = this->input->size;
        archive.open(MZ_OPEN_MODE_READ);
        auto status = mz_zip_goto_first_entry(archive.handle);
        while (status == MZ_OK) {
            mz_zip_file* entry = nullptr;
            check(mz_zip_entry_get_info(archive.handle, &entry), "Cannot read ZIP entry header");
            if (!entry->filename || entry->uncompressed_size < 0) {
                throw FileException("Invalid ZIP entry metadata");
            }
            const auto name = entryName(*entry);
            indices.emplace(name, entryList.size());
            entryList.push_back(
                {.name = name,
                 .size = static_cast<std::uint64_t>(entry->uncompressed_size),
                 .isDirectory = name.back() == '/'}
            );
            positions.push_back(mz_zip_get_entry(archive.handle));
            status = mz_zip_goto_next_entry(archive.handle);
        }
        if (status != MZ_END_OF_LIST) {
            check(status, "Cannot read ZIP directory");
        }
    }

    explicit Impl(const std::string& path)
        : file(std::make_unique<QSaveFile>(QString::fromUtf8(path.c_str())))
    {
        file->setDirectWriteFallback(false);
        if (!file->open(QIODevice::WriteOnly)) {
            throw FileException("Cannot create ZIP archive", path);
        }
        initializeWriter();
    }

    explicit Impl(std::ostream& output)
        : output(&output)
    {
        initializeWriter();
    }

    void initializeWriter()
    {
        writer = std::make_unique<Archive>();
        auto& stream = writer->stream;
        stream.file = file.get();
        stream.output = output;
        if (output) {
            if (!*output || !output->rdbuf()) {
                throw FileException("Cannot write ZIP output stream");
            }
            const auto position = output->rdbuf()->pubseekoff(0, std::ios::cur, std::ios::out);
            stream.seekable = position != std::ostream::pos_type(-1);
            if (stream.seekable) {
                stream.outputStart = static_cast<std::streamoff>(position);
            }
        }
        writer->open(MZ_OPEN_MODE_WRITE | MZ_OPEN_MODE_CREATE);
        // Old FreeCAD readers require sizes in local headers. Seekable outputs
        // can backfill them; genuinely sequential outputs need data descriptors.
        check(
            mz_zip_set_data_descriptor(writer->handle, stream.seekable ? 0 : 1),
            "Cannot configure ZIP entry headers"
        );
        buffer = std::make_unique<OutputBuffer>(writer->handle);
        entryOutput = std::make_unique<std::ostream>(buffer.get());
        entryOutput->exceptions(std::ios::badbit);
    }

    void requireOpen() const
    {
        if (closed) {
            throw RuntimeError("ZIP archive is closed");
        }
    }

    void requireReadOnly() const
    {
        requireOpen();
        if (!input) {
            throw RuntimeError("ZIP entries can only be read in ReadOnly mode");
        }
    }

    void requireWritable() const
    {
        requireOpen();
        if (!writer) {
            throw RuntimeError("ZIP archive is read-only");
        }
    }

    void startEntry(const std::string& name, bool compress, std::uint64_t size = 0)
    {
        if (names.contains(name)) {
            throw ValueError("ZIP entry has already been written: " + name);
        }
        if (name.size() > std::numeric_limits<std::uint16_t>::max()
            || size > static_cast<std::uint64_t>(std::numeric_limits<int64_t>::max())) {
            throw ValueError("ZIP entry name or size is too large");
        }
        mz_zip_file entry {};
        entry.filename = name.c_str();
        entry.flag = MZ_ZIP_FLAG_UTF8;
        entry.compression_method = compress && compressionLevel != 0 ? MZ_COMPRESS_METHOD_DEFLATE
                                                                     : MZ_COMPRESS_METHOD_STORE;
        entry.modified_date = std::time(nullptr);
        entry.uncompressed_size = static_cast<int64_t>(size);
        check(
            mz_zip_entry_write_open(writer->handle, &entry, compressionLevel, 0, nullptr),
            "Cannot start ZIP entry '" + name + "'"
        );
        names.insert(name);
        buffer->written = 0;
        entryOutput->clear();
        pendingEntry = true;
    }

    std::size_t locate(const std::string& name, MatchPath match) const
    {
        checkName(name);
        if (match == MatchPath::FullPath) {
            const auto entry = indices.find(name);
            return entry == indices.end() ? entryList.size() : entry->second;
        }
        if (match != MatchPath::FileName) {
            throw ValueError("Invalid ZIP entry path matching mode");
        }
        for (std::size_t index = 0; index < entryList.size(); ++index) {
            const auto& candidate = entryList[index].name;
            const auto offset = candidate.find_last_of('/');
            if (candidate.compare(offset == std::string::npos ? 0 : offset + 1, std::string::npos, name)
                == 0) {
                return index;
            }
        }
        return entryList.size();
    }

    std::shared_ptr<Input> input;
    std::vector<Entry> entryList;
    std::vector<int64_t> positions;
    std::unordered_map<std::string, std::size_t> indices;
    std::unique_ptr<QSaveFile> file;
    std::ostream* output {nullptr};
    std::unique_ptr<Archive> writer;
    std::unique_ptr<OutputBuffer> buffer;
    std::unique_ptr<std::ostream> entryOutput;
    std::set<std::string> names;
    bool pendingEntry {false};
    int compressionLevel {-1};
    bool closed {false};
};

ZipArchive::ZipArchive(const std::string& path, Mode mode)
{
    checkName(path);
    switch (mode) {
        case Mode::ReadOnly:
            impl = std::make_unique<Impl>(std::make_shared<Input>(path));
            break;
        case Mode::Create:
            impl = std::make_unique<Impl>(path);
            break;
        default:
            throw ValueError("Invalid ZIP archive mode");
    }
}

ZipArchive::ZipArchive(std::istream& input, std::uint64_t startOffset, std::uint64_t endOffset)
    : impl(std::make_unique<Impl>(std::make_shared<Input>(input, startOffset, endOffset)))
{}

ZipArchive::ZipArchive(std::ostream& output, Mode mode)
{
    if (mode != Mode::Create) {
        throw ValueError("ZIP output streams require Create mode");
    }
    impl = std::make_unique<Impl>(output);
}

ZipArchive::~ZipArchive() = default;

const std::vector<ZipArchive::Entry>& ZipArchive::entries() const
{
    impl->requireReadOnly();
    return impl->entryList;
}

bool ZipArchive::hasEntry(const std::string& name, MatchPath match) const
{
    impl->requireReadOnly();
    return impl->locate(name, match) != impl->entryList.size();
}

std::unique_ptr<std::istream> ZipArchive::openEntry(const std::string& name, MatchPath match) const
{
    impl->requireReadOnly();
    const auto index = impl->locate(name, match);
    if (index == impl->entryList.size()) {
        throw FileException("Cannot locate ZIP entry '" + name + "'");
    }
    return std::make_unique<EntryStream>(impl->input, impl->positions[index], impl->entryList[index].size);
}

void ZipArchive::readEntry(const std::string& name, std::ostream& output, MatchPath match) const
{
    auto input = openEntry(name, match);
    std::array<char, 65536> buffer;
    for (;;) {
        input->read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto count = input->gcount();
        if (count == 0) {
            break;
        }
        try {
            output.write(buffer.data(), count);
        }
        catch (const std::ios_base::failure&) {
            throw FileException("Cannot write output for ZIP entry '" + name + "'");
        }
        if (!output) {
            throw FileException("Cannot write output for ZIP entry '" + name + "'");
        }
    }
}

std::string ZipArchive::readEntry(const std::string& name, MatchPath match) const
{
    std::ostringstream output;
    readEntry(name, output, match);
    return output.str();
}

void ZipArchive::setCompressionLevel(int level)
{
    impl->requireWritable();
    if (level < -1 || level > 9) {
        throw ValueError("ZIP compression level must be between -1 and 9");
    }
    if (!impl->names.empty()) {
        throw RuntimeError("ZIP compression level must be set before writing entries");
    }
    impl->compressionLevel = level;
}

void ZipArchive::setComment(const std::string& comment)
{
    impl->requireWritable();
    if (comment.size() > std::numeric_limits<std::uint16_t>::max()
        || comment.find('\0') != std::string::npos) {
        throw ValueError("ZIP archive comments must fit in 65535 bytes and contain no NUL bytes");
    }
    check(mz_zip_set_comment(impl->writer->handle, comment.c_str()), "Cannot set ZIP archive comment");
}

void ZipArchive::addEntry(const std::string& name, std::string_view data, bool compress)
{
    impl->requireWritable();
    checkName(name);
    endEntry();
    impl->startEntry(name, compress, data.size());
    impl->entryOutput->write(data.data(), static_cast<std::streamsize>(data.size()));
    endEntry();
}

void ZipArchive::addFile(const std::string& name, const std::string& path, bool compress)
{
    impl->requireWritable();
    checkName(name);
    checkName(path);
    Base::ifstream input(FileInfo(path), std::ios::binary);
    if (!input) {
        throw FileException("Cannot open ZIP source file", path);
    }
    auto& output = beginEntry(name, compress);
    std::array<char, 65536> buffer;
    while (input) {
        input.read(buffer.data(), buffer.size());
        output.write(buffer.data(), input.gcount());
    }
    if (input.bad() || !input.eof()) {
        discard();
        throw FileException("Cannot read ZIP source file", path);
    }
    endEntry();
}

std::ostream& ZipArchive::beginEntry(const std::string& name, bool compress)
{
    impl->requireWritable();
    checkName(name);
    endEntry();
    impl->startEntry(name, compress);
    return *impl->entryOutput;
}

std::ostream& ZipArchive::entryStream()
{
    return const_cast<std::ostream&>(std::as_const(*this).entryStream());
}

const std::ostream& ZipArchive::entryStream() const
{
    impl->requireWritable();
    if (!impl->pendingEntry) {
        throw RuntimeError("No ZIP entry is open for writing");
    }
    return *impl->entryOutput;
}

void ZipArchive::endEntry()
{
    impl->requireWritable();
    if (!impl->pendingEntry) {
        return;
    }
    try {
        impl->entryOutput->flush();
    }
    catch (const std::ios_base::failure&) {
        throw FileException("Cannot flush ZIP entry");
    }
    if (!*impl->entryOutput) {
        throw FileException("Cannot finalize failed ZIP entry");
    }
    if (impl->writer->stream.seekable) {
        // The size is now known. Backfill ordinary ZIP32 sizes for small entries,
        // rather than leaving ZIP64 sentinels that old FreeCAD readers cannot use.
        mz_zip_file* entry = nullptr;
        check(mz_zip_entry_get_info(impl->writer->handle, &entry), "Cannot finalize ZIP entry");
        entry->uncompressed_size = static_cast<int64_t>(impl->buffer->written);
        if (impl->buffer->written == 0) {
            entry->zip64 = MZ_ZIP64_DISABLE;
        }
        // Zipios++ mistakes the deflate speed hint for a data descriptor.
        // These advisory flags are unnecessary for decompression.
        entry->flag &= ~(MZ_ZIP_FLAG_DEFLATE_FAST | MZ_ZIP_FLAG_DEFLATE_MAX);
        auto& stream = impl->writer->stream;
        const auto end = stream.position;
        check(mz_stream_seek(&stream, entry->disk_offset + 6, MZ_SEEK_SET), "Cannot update ZIP flags");
        check(mz_stream_write_uint16(&stream, entry->flag), "Cannot update ZIP flags");
        check(mz_stream_seek(&stream, end, MZ_SEEK_SET), "Cannot restore ZIP output position");
    }
    check(mz_zip_entry_close(impl->writer->handle), "Cannot finalize ZIP entry");
    check(impl->writer->stream.status, "Cannot write ZIP output");
    impl->pendingEntry = false;
}

void ZipArchive::close()
{
    if (impl->closed) {
        return;
    }
    if (impl->input) {
        impl->input.reset();
        impl->closed = true;
        return;
    }
    try {
        endEntry();
        impl->writer->close();
        impl->writer.reset();
        if (impl->file && !impl->file->commit()) {
            throw FileException("Cannot commit ZIP archive");
        }
        if (impl->output) {
            try {
                impl->output->flush();
            }
            catch (const std::ios_base::failure&) {
                throw FileException("Cannot flush ZIP output stream");
            }
            if (!*impl->output) {
                throw FileException("Cannot flush ZIP output stream");
            }
        }
        impl->closed = true;
    }
    catch (...) {
        discard();
        throw;
    }
}

void ZipArchive::discard() noexcept
{
    impl->writer.reset();
    impl->input.reset();
    if (impl->file) {
        impl->file->cancelWriting();
    }
    impl->closed = true;
}

}  // namespace Base
