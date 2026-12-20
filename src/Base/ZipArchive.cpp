// SPDX-License-Identifier: LGPL-2.1-or-later
// SPDX-FileNotice: Part of the FreeCAD project.

#include "ZipArchive.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <istream>
#include <limits>
#include <locale.h>
#include <new>
#include <optional>
#include <ostream>
#include <set>
#include <sstream>
#include <utility>

#include <QSaveFile>
#include <archive.h>
#include <archive_entry.h>

#include "Exception.h"
#include "Stream.h"

namespace Base
{
namespace
{
struct ReadDeleter
{
    void operator()(archive* handle) const
    {
        archive_read_free(handle);
    }
};

struct WriteDeleter
{
    void operator()(archive* handle) const
    {
        // Destruction must not finish an archive or write to a borrowed stream.
        archive_write_fail(handle);
        archive_write_free(handle);
    }
};

using ReadArchive = std::unique_ptr<archive, ReadDeleter>;
using WriteArchive = std::unique_ptr<archive, WriteDeleter>;
using ArchiveEntry = std::unique_ptr<archive_entry, decltype(&archive_entry_free)>;

// Libarchive converts names through LC_CTYPE even when using its UTF-8 entry API.
// Use a thread-local locale: changing the process locale would affect other serializers.
class Utf8Locale
{
public:
    Utf8Locale()
    {
#ifdef _WIN32
        previous = setlocale(LC_CTYPE, nullptr);
        threading = _configthreadlocale(_ENABLE_PER_THREAD_LOCALE);
        if (!setlocale(LC_CTYPE, ".UTF8")) {
            _configthreadlocale(threading);
            throw FileException("Cannot enable UTF-8 ZIP entry names");
        }
#else
        previous = uselocale(nullptr);
        current = duplocale(previous);
        if (!current) {
            throw FileException("Cannot preserve ZIP thread locale");
        }
        const auto updated = newlocale(
            LC_CTYPE_MASK,
# ifdef __APPLE__
            "en_US.UTF-8",
# else
            "C.UTF-8",
# endif
            current
        );
        if (!updated) {
            freelocale(current);
            throw FileException("Cannot enable UTF-8 ZIP entry names");
        }
        current = updated;
        uselocale(current);
#endif
    }

    ~Utf8Locale()
    {
#ifdef _WIN32
        setlocale(LC_CTYPE, previous.c_str());
        _configthreadlocale(threading);
#else
        uselocale(previous);
        freelocale(current);
#endif
    }

    Utf8Locale(const Utf8Locale&) = delete;
    Utf8Locale& operator=(const Utf8Locale&) = delete;

private:
#ifdef _WIN32
    std::string previous;
    int threading;
#else
    locale_t previous;
    locale_t current;
#endif
};

[[noreturn]] void fail(archive* handle, const std::string& operation)
{
    const char* error = archive_error_string(handle);
    throw FileException(operation + (error ? ": " + std::string(error) : ""));
}

void checkName(const std::string& name)
{
    if (name.empty() || name.find('\0') != std::string::npos) {
        throw ValueError("ZIP entry names and paths must be nonempty and contain no NUL bytes");
    }
}

void checkCompressionLevel(int level)
{
    if (level < -1 || level > 9) {
        throw ValueError("ZIP compression level must be between -1 and 9");
    }
}

// Each reader has its own cursor and buffer. The underlying seekable stream can be shared,
// allowing entry streams to outlive their archive and to be read interleaved.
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
            // An empty ZIP consists only of its EOCD and optional comment.
            if (size >= 22 && size <= 22 + 65535) {
                std::array<char, 22> header;
                stream.seekg(start, std::ios::beg);
                stream.read(header.data(), header.size());
                if (!stream) {
                    throw FileException("Cannot read ZIP input stream");
                }
                const auto commentSize = static_cast<unsigned char>(header[20])
                    + (static_cast<unsigned char>(header[21]) << 8);
                emptyArchive = std::equal(header.begin(), header.begin() + 4, "PK\005\006")
                    && std::all_of(header.begin() + 4,
                                   header.begin() + 20,
                                   [](char c) { return c == 0; })
                    && size == 22 + commentSize;
            }
        }
        catch (const std::ios_base::failure&) {
            throw FileException("Cannot seek ZIP input stream");
        }
    }

    std::unique_ptr<Base::ifstream> owned;
    std::istream& stream;
    std::streamoff start {0};
    std::streamoff size {0};
    bool emptyArchive {false};
};

class Reader
{
public:
    explicit Reader(std::shared_ptr<Input> input)
        : input(std::move(input))
        , handle(archive_read_new())
    {
        const Utf8Locale locale;
        if (!handle) {
            throw std::bad_alloc();
        }
        // Libarchive 3.8.9 misses an EOCD at offset zero in its seekable ZIP bidder.
        // Enable the streaming fallback only for a verified empty archive; other
        // inputs must have a valid central directory rather than falling back on local headers.
        const auto status = this->input->emptyArchive
            ? archive_read_support_format_zip(handle.get())
            : archive_read_support_format_zip_seekable(handle.get());
        if (status != ARCHIVE_OK
            || archive_read_set_format_option(handle.get(), "zip", "mac-ext", nullptr) != ARCHIVE_OK
            || archive_read_set_seek_callback(handle.get(), seek) != ARCHIVE_OK
            || archive_read_open2(handle.get(), this, nullptr, read, skip, nullptr) != ARCHIVE_OK) {
            fail(handle.get(), "Cannot open ZIP archive");
        }
    }

    archive_entry* next()
    {
        const Utf8Locale locale;
        archive_entry* entry = nullptr;
        const auto status = archive_read_next_header(handle.get(), &entry);
        if (status == ARCHIVE_EOF) {
            return nullptr;
        }
        if (status != ARCHIVE_OK) {
            fail(handle.get(), "Cannot read ZIP entry header");
        }
        return entry;
    }

    std::streamsize readData(char* data, std::size_t size)
    {
        const auto count = archive_read_data(handle.get(), data, size);
        if (count < 0) {
            fail(handle.get(), "Cannot read ZIP entry");
        }
        return static_cast<std::streamsize>(count);
    }

private:
    static la_ssize_t read(archive* handle, void* context, const void** data) noexcept
    {
        auto& self = *static_cast<Reader*>(context);
        try {
            const auto count = static_cast<std::streamsize>(
                std::min<std::streamoff>(self.buffer.size(), self.input->size - self.position)
            );
            *data = self.buffer.data();
            if (count == 0) {
                return 0;
            }
            auto& stream = self.input->stream;
            stream.clear();
            stream.seekg(self.input->start + self.position, std::ios::beg);
            stream.read(self.buffer.data(), count);
            if (!stream) {
                archive_set_error(handle, EIO, "Cannot read ZIP input stream");
                return -1;
            }
            self.position += count;
            return count;
        }
        catch (...) {
            archive_set_error(handle, EIO, "Cannot read ZIP input stream");
            return -1;
        }
    }

    static la_int64_t skip(archive*, void* context, la_int64_t offset) noexcept
    {
        auto& self = *static_cast<Reader*>(context);
        const auto count = std::clamp<la_int64_t>(offset, 0, self.input->size - self.position);
        self.position += count;
        return count;
    }

    static la_int64_t seek(archive* handle, void* context, la_int64_t offset, int whence) noexcept
    {
        auto& self = *static_cast<Reader*>(context);
        la_int64_t base = 0;
        switch (whence) {
            case SEEK_SET:
                break;
            case SEEK_CUR:
                base = self.position;
                break;
            case SEEK_END:
                base = self.input->size;
                break;
            default:
                archive_set_error(handle, EINVAL, "Invalid ZIP seek origin");
                return ARCHIVE_FATAL;
        }
        if (offset < -base || offset > self.input->size - base) {
            archive_set_error(handle, EINVAL, "ZIP seek outside input stream");
            return ARCHIVE_FATAL;
        }
        self.position = base + offset;
        return self.position;
    }

    std::shared_ptr<Input> input;
    std::streamoff position {0};
    std::array<char, 65536> buffer;
    ReadArchive handle;
};

class EntryBuffer: public std::streambuf
{
public:
    EntryBuffer(std::shared_ptr<Input> input, std::size_t index)
        : reader(std::move(input))
    {
        for (std::size_t i = 0; i <= index; ++i) {
            if (!reader.next()) {
                throw FileException("Cannot locate ZIP entry");
            }
        }
    }

protected:
    int_type underflow() override
    {
        if (gptr() != egptr()) {
            return traits_type::to_int_type(*gptr());
        }
        const auto count = reader.readData(buffer.data(), buffer.size());
        if (count == 0) {
            return traits_type::eof();
        }
        setg(buffer.data(), buffer.data(), buffer.data() + count);
        return traits_type::to_int_type(*gptr());
    }

private:
    Reader reader;
    std::array<char, 65536> buffer;
};

class EntryStream: public std::istream
{
public:
    EntryStream(std::shared_ptr<Input> input, std::size_t index)
        : std::istream(nullptr)
        , buffer(std::move(input), index)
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
    explicit OutputBuffer(archive* handle)
        : handle(handle)
    {
        setp(buffer.data(), buffer.data() + buffer.size());
    }

protected:
    int sync() override
    {
        flush();
        return 0;
    }

    int_type overflow(int_type value) override
    {
        flush();
        if (traits_type::eq_int_type(value, traits_type::eof())) {
            return traits_type::not_eof(value);
        }
        *pptr() = traits_type::to_char_type(value);
        pbump(1);
        return value;
    }

private:
    void flush()
    {
        const auto size = pptr() - pbase();
        std::ptrdiff_t written = 0;
        while (written < size) {
            const auto count = archive_write_data(
                handle,
                pbase() + written,
                static_cast<std::size_t>(size - written)
            );
            if (count <= 0) {
                fail(handle, "Cannot write ZIP entry");
            }
            written += count;
        }
        pbump(-static_cast<int>(size));
    }

    archive* handle;
    std::array<char, 65536> buffer;
};
}  // namespace

class ZipArchive::Impl
{
public:
    explicit Impl(std::shared_ptr<Input> input)
        : input(std::move(input))
    {
        const Utf8Locale locale;
        Reader reader(this->input);
        while (auto* entry = reader.next()) {
            const char* name = archive_entry_pathname_utf8(entry);
            if (!name || !archive_entry_size_is_set(entry) || archive_entry_size(entry) < 0) {
                throw FileException("Invalid ZIP entry metadata");
            }
            const std::string entryName(name);
            entryList.push_back(
                {.name = entryName,
                 .size = static_cast<std::uint64_t>(archive_entry_size(entry)),
                 .isDirectory = !entryName.empty() && entryName.back() == '/'}
            );
        }
    }

    explicit Impl(const std::string& path)
        : file(std::make_unique<QSaveFile>(QString::fromUtf8(path.c_str())))
    {
        // Do not fall back to overwriting the destination if a temporary archive cannot be made.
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
        const Utf8Locale locale;
        writer.reset(archive_write_new());
        if (!writer) {
            throw std::bad_alloc();
        }
        if (archive_write_set_format_zip(writer.get()) != ARCHIVE_OK
            || archive_write_set_bytes_per_block(writer.get(), 0) != ARCHIVE_OK
            || archive_write_set_format_option(writer.get(), "zip", "hdrcharset", "UTF-8")
                != ARCHIVE_OK) {
            fail(writer.get(), "Cannot create ZIP writer");
        }
        buffer = std::make_unique<OutputBuffer>(writer.get());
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

    void openWriter()
    {
        if (!writerOpened) {
            if (archive_write_open(writer.get(), this, nullptr, write, nullptr) != ARCHIVE_OK) {
                fail(writer.get(), "Cannot open ZIP output");
            }
            writerOpened = true;
        }
    }

    void startEntry(const std::string& name, bool compress, std::optional<std::uint64_t> size = {})
    {
        const Utf8Locale locale;
        if (names.contains(name)) {
            throw ValueError("ZIP entry has already been written: " + name);
        }
        ArchiveEntry entry(archive_entry_new(), archive_entry_free);
        if (!entry) {
            throw std::bad_alloc();
        }
        archive_entry_set_pathname_utf8(entry.get(), name.c_str());
        archive_entry_set_filetype(entry.get(), name.back() == '/' ? AE_IFDIR : AE_IFREG);
        archive_entry_set_perm(entry.get(), 0644);
        if (size) {
            if (*size > static_cast<std::uint64_t>(std::numeric_limits<la_int64_t>::max())) {
                throw ValueError("ZIP entry is too large");
            }
            archive_entry_set_size(entry.get(), static_cast<la_int64_t>(*size));
        }
        openWriter();
        const auto status = compress && compressionLevel != 0
            ? archive_write_zip_set_compression_deflate(writer.get())
            : archive_write_zip_set_compression_store(writer.get());
        if (status != ARCHIVE_OK || archive_write_header(writer.get(), entry.get()) != ARCHIVE_OK) {
            fail(writer.get(), "Cannot start ZIP entry '" + name + "'");
        }
        names.insert(name);
        entryOutput->clear();
        pendingEntry = true;
    }

    std::size_t locate(const std::string& name, MatchPath match) const
    {
        checkName(name);
        if (match != MatchPath::FullPath && match != MatchPath::FileName) {
            throw ValueError("Invalid ZIP entry path matching mode");
        }
        for (std::size_t index = 0; index < entryList.size(); ++index) {
            const auto& candidate = entryList[index].name;
            const auto offset = match == MatchPath::FileName ? candidate.find_last_of('/')
                                                             : std::string::npos;
            if (candidate.compare(offset == std::string::npos ? 0 : offset + 1, std::string::npos, name)
                == 0) {
                return index;
            }
        }
        return entryList.size();
    }

    static la_ssize_t write(archive* handle, void* context, const void* data, std::size_t size) noexcept
    {
        auto& self = *static_cast<Impl*>(context);
        try {
            if (self.file) {
                const auto count
                    = self.file->write(static_cast<const char*>(data), static_cast<qint64>(size));
                if (count == static_cast<qint64>(size)) {
                    return count;
                }
            }
            else {
                self.output->write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
                if (*self.output) {
                    return static_cast<la_ssize_t>(size);
                }
            }
        }
        catch (...) {
            // C++ exceptions must not escape through libarchive's C callbacks.
        }
        archive_set_error(handle, EIO, "Cannot write ZIP output");
        return -1;
    }

    std::shared_ptr<Input> input;
    std::vector<Entry> entryList;
    std::unique_ptr<QSaveFile> file;
    std::ostream* output {nullptr};
    WriteArchive writer;
    std::unique_ptr<OutputBuffer> buffer;
    std::unique_ptr<std::ostream> entryOutput;
    std::set<std::string> names;
    bool pendingEntry {false};
    bool writerOpened {false};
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
    return std::make_unique<EntryStream>(impl->input, index);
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
    checkCompressionLevel(level);
    if (impl->writerOpened) {
        throw RuntimeError("ZIP compression level must be set before writing entries");
    }
    const auto value = std::to_string(level < 0 ? 6 : level);
    if (archive_write_set_format_option(impl->writer.get(), "zip", "compression-level", value.c_str())
        != ARCHIVE_OK) {
        fail(impl->writer.get(), "Cannot set ZIP compression level");
    }
    impl->compressionLevel = level;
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
    if (archive_write_finish_entry(impl->writer.get()) != ARCHIVE_OK) {
        fail(impl->writer.get(), "Cannot finalize ZIP entry");
    }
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
        impl->openWriter();
        if (archive_write_close(impl->writer.get()) != ARCHIVE_OK) {
            fail(impl->writer.get(), "Cannot close ZIP archive");
        }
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
