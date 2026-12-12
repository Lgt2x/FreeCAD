// SPDX-License-Identifier: LGPL-2.1-or-later
// Copyright (c) 2002 Jürgen Riegel <juergen.riegel@web.de>

#pragma once

#include "Exception.h"
#include "FileInfo.h"

namespace Base
{
class BaseExport FileException: public Exception
{
public:
    explicit FileException(
        const std::string& message = "Unknown file exception happened",
        const std::string& fileName = ""
    );
    FileException(const std::string& message, const FileInfo& File);

    const char* what() const noexcept override;
    void reportException() const override;
    std::string getTranslatedMessage() const override;
    std::string getFileName() const;
    PyObject* getPyObject() override;

    void setPyObject(PyObject* pydict) override;

    PyObject* getPyExceptionType() const override;

private:
    FileInfo file;
    // necessary   for what() legacy behaviour as it returns a buffer that
    // can not be of a temporary object to be destroyed at end of what()
    std::string _sErrMsgAndFileName;
    void setFileName(const std::string& fileName);
};

class BaseExport FileNotFoundException: public FileException
{
public:
    explicit FileNotFoundException(const std::string& fileName);
    explicit FileNotFoundException(const FileInfo& file);
};

class BaseExport FileReadPermissionException: public FileException
{
public:
    explicit FileReadPermissionException(const std::string& fileName);
    explicit FileReadPermissionException(const FileInfo& file);
};

class BaseExport FileWritePermissionException: public FileException
{
public:
    explicit FileWritePermissionException(const std::string& fileName);
    explicit FileWritePermissionException(const FileInfo& file);
};

class BaseExport FileFormatException: public FileException
{
public:
    explicit FileFormatException(const std::string& fileName = "");
    explicit FileFormatException(const FileInfo& file);
};

class BaseExport FileReadException: public FileException
{
public:
    explicit FileReadException(const std::string& fileName);
    explicit FileReadException(const FileInfo& file);
};

class BaseExport FileWriteException: public FileException
{
public:
    explicit FileWriteException(const std::string& fileName);
    explicit FileWriteException(const FileInfo& file);
};

class BaseExport DirectoryNotFoundException: public FileException
{
public:
    explicit DirectoryNotFoundException(const std::string& dirName);
    explicit DirectoryNotFoundException(const FileInfo& directory);
};

class BaseExport FileSystemError: public Exception
{
public:
    explicit FileSystemError(const std::string& message = "File system error");
    FileSystemError(const FileSystemError&) = default;
    FileSystemError(FileSystemError&&) = default;

    ~FileSystemError() noexcept override = default;
    FileSystemError& operator=(const FileSystemError&) = default;
    FileSystemError& operator=(FileSystemError&&) = default;

    PyObject* getPyExceptionType() const override;
};

}  // namespace Base
