// SPDX-License-Identifier: LGPL-2.1-or-later

#pragma once

#include <filesystem>
#include <iosfwd>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <map>

#include <FCGlobal.h>

namespace fs = std::filesystem;

namespace Base
{

/**
 * Internal structure storing a XML hierarchy,
 * hiding the actual XML parsing library to internal consumers.
 *
 * This structure is recursive, children elements are owned by their parent.
 * Implicit copies are disabled, use the `clone` function for a deep copy of the structure.
 */
struct BaseExport XMLElement
{
    XMLElement() = default;
    ~XMLElement() = default;

    std::string tag;           // Qualified name, including any namespace prefix.
    std::string namespaceURI;  // Empty for an element outside a namespace.
    std::map<std::string, std::string> attrs;
    /// Namespace URIs keyed by qualified attribute name; unqualified attributes need no entry.
    /// Set these URIs and namespaceURI when constructing namespaced nodes.
    std::map<std::string, std::string> attributeNamespaces;
    std::vector<std::unique_ptr<XMLElement>> children;
    std::string content;  // Concatenated direct text and CDATA

    std::string_view localName() const;

    // Disable costly recursive copies
    FC_DISABLE_COPY(XMLElement)

    // Accept move semantics
    FC_DEFAULT_MOVE(XMLElement)

    // Explicit deep copy
    std::unique_ptr<XMLElement> clone() const;
};

/**
 * Initialize the XML backend, safe to call multiple times.
 * Done automatically when calling parse/save fuctions
 */
BaseExport void InitializeXML();

/**
 * Release the XML backend.
 */
BaseExport void TerminateXML();

/**
 * Escape &, <, >, ' and " in UTF-8 text
 */
BaseExport std::string EscapeXML(std::string_view input);

/** @name XML parsing */
///@{

enum class XMLParseMode
{
    Strict,
    /// Force UTF-8 decoding and replace NUL and invalid UTF-8 bytes with '?'.
    /// Only for legacy UTF-8 documents; XML structure, namespaces and DTD restrictions still apply.
    LegacyUTF8
};

/**
 * Parse XML bytes using the document's declared encoding (UTF-8 by default) in Strict mode.
 * LegacyUTF8 mode repairs known UTF-8 documents before parsing.
 * Namespace-aware; throws XMLBaseException on malformed XML or any DTD declaration.
 * External resources are never loaded.
 */
BaseExport std::unique_ptr<XMLElement> ParseXMLBytes(
    std::string_view bytes,
    XMLParseMode mode = XMLParseMode::Strict
);

/**
 * Parse from the stream's current position without seeking or taking ownership of it.
 * The stream must remain readable for the call. Throws XMLBaseException on XML or I/O errors.
 */
BaseExport std::unique_ptr<XMLElement> ParseXMLStream(
    std::istream& input,
    XMLParseMode mode = XMLParseMode::Strict
);

/**
 * Parse an XML document stored on disk.
 * Throws `XMLBaseException` on error.
 */
BaseExport std::unique_ptr<XMLElement> ParseXMLFile(
    const fs::path& path,
    XMLParseMode mode = XMLParseMode::Strict
);

///@}

/** @name XML serialization */
///@{

/// Serialize as UTF-8 XML, escaping content (including text originally read from CDATA).
/// Throws XMLBaseException for invalid UTF-8, XML 1.0 characters or names.
BaseExport std::string SaveXMLToString(const XMLElement& xmlTree);

/**
 * Save an XML document to disk.
 * Throws `XMLBaseException` on error.
 */
BaseExport void SaveXMLToFile(const fs::path& path, const XMLElement& xmlTree);

///@}

/**
 * Verify the conformance of an XML document to an XSD schema.
 * Only the supplied schema is used; external resources and DTDs are rejected.
 * Return std::nullopt on success, or a list of errors on failure.
 */
BaseExport std::optional<std::vector<std::string>> CheckXMLDocument(
    const XMLElement& xmlTree,
    const std::string& xsdString
);

}  // namespace Base
