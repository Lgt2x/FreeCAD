// SPDX-License-Identifier: LGPL-2.1-or-later

#include "XMLParser.h"

#include <algorithm>
#include <cstdint>
#include <format>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <unicode/utf8.h>

#include <xercesc/dom/DOM.hpp>
#include <xercesc/dom/DOMDocument.hpp>
#include <xercesc/dom/DOMElement.hpp>
#include <xercesc/dom/DOMNamedNodeMap.hpp>
#include <xercesc/dom/DOMNode.hpp>
#include <xercesc/framework/LocalFileFormatTarget.hpp>
#include <xercesc/framework/LocalFileInputSource.hpp>
#include <xercesc/framework/MemBufFormatTarget.hpp>
#include <xercesc/framework/MemBufInputSource.hpp>
#include <xercesc/parsers/XercesDOMParser.hpp>
#include <xercesc/sax/EntityResolver.hpp>
#include <xercesc/sax/ErrorHandler.hpp>
#include <xercesc/sax/InputSource.hpp>
#include <xercesc/sax/SAXException.hpp>
#include <xercesc/sax/SAXParseException.hpp>
#include <xercesc/util/BinInputStream.hpp>
#include <xercesc/util/PlatformUtils.hpp>
#include <xercesc/util/SecurityManager.hpp>
#include <xercesc/util/TransService.hpp>
#include <xercesc/util/XMLChar.hpp>
#include <xercesc/util/XMLException.hpp>
#include <xercesc/util/XMLUni.hpp>
#include <xercesc/util/XercesDefs.hpp>
#include <xercesc/util/XercesVersion.hpp>


#include "Exception.h"

using namespace XERCES_CPP_NAMESPACE;

namespace
{

bool xmlInitialized {false};

std::string sanitizeLegacyUTF8(std::string_view bytes)
{
    std::string result(bytes);
    for (std::size_t offset = 0; offset < result.size();) {
        const auto* data = reinterpret_cast<const std::uint8_t*>(result.data() + offset);
        const auto length = static_cast<std::int32_t>(
            std::min<std::size_t>(result.size() - offset, U8_MAX_LENGTH)
        );
        std::int32_t consumed = 0;
        UChar32 character;
        U8_NEXT(data, consumed, length, character);
        if (character <= 0) {
            std::fill_n(result.data() + offset, consumed, '?');
        }
        offset += consumed;
    }
    return result;
}

std::string toUTF8(const XMLCh* text)
{
    if (!text) {
        return {};
    }
    const TranscodeToStr converted(text, "UTF-8");
    return {reinterpret_cast<const char*>(converted.str()), converted.length()};
}

std::basic_string<XMLCh> fromUTF8(std::string_view text)
{
    const TranscodeFromStr converted(
        reinterpret_cast<const XMLByte*>(text.empty() ? "" : text.data()),
        text.size(),
        "UTF-8"
    );
    for (XMLSize_t i = 0; i < converted.length(); ++i) {
        const auto ch = converted.str()[i];
        if (ch >= 0xD800 && ch <= 0xDBFF && i + 1 < converted.length()) {
            if (XMLChar1_0::isXMLChar(ch, converted.str()[i + 1])) {
                ++i;
                continue;
            }
        }
        if (!XMLChar1_0::isXMLChar(ch)) {
            throw Base::XMLBaseException("Invalid XML 1.0 character");
        }
    }
    return {converted.str(), converted.length()};
}

class ExternalResourceBlocker: public EntityResolver
{
public:
    InputSource* resolveEntity(const XMLCh*, const XMLCh*) override
    {
        throw Base::XMLBaseException("External XML resources are not supported");
    }
};

class XMLDocumentParser: public XercesDOMParser
{
public:
    XMLDocumentParser(SecurityManager& security, EntityResolver& resolver)
    {
        security.setEntityExpansionLimit(0);
        setSecurityManager(&security);
        setEntityResolver(&resolver);
        setDisableDefaultEntityResolution(true);
        setLoadExternalDTD(false);
        setDoXInclude(false);
        setDoNamespaces(true);
    }

    // Use the callback for compatibility with the oldest supported Xerces versions.
    void doctypeDecl(const DTDElementDecl&, const XMLCh*, const XMLCh*, bool, bool) override
    {
        throw Base::XMLBaseException("Document type declarations are not supported");
    }
};

template<typename T>
// RAII utility to release Xerces object when out of scope
struct XMLRelease
{
    void operator()(T* object) const
    {
        if (object) {
            object->release();
        }
    }
};

class XMLStreamInput: public BinInputStream
{
public:
    explicit XMLStreamInput(std::istream& input)
        : input(input)
    {}

    XMLFilePos curPos() const override
    {
        return position;
    }

    XMLSize_t readBytes(XMLByte* const buffer, const XMLSize_t size) override
    {
        const auto count = static_cast<std::streamsize>(
            std::min<XMLSize_t>(size, std::numeric_limits<std::streamsize>::max())
        );
        try {
            input.read(reinterpret_cast<char*>(buffer), count);
        }
        catch (const std::ios_base::failure&) {
            if (!input.eof() || input.bad()) {
                throw Base::XMLBaseException("Failed to read XML stream");
            }
        }
        catch (const std::bad_alloc&) {
            throw;
        }
        catch (...) {
            if (!input.bad()) {
                throw;
            }
            throw Base::XMLBaseException("Failed to read XML stream");
        }
        if (input.bad() || (input.fail() && !input.eof())) {
            throw Base::XMLBaseException("Failed to read XML stream");
        }
        const auto read = static_cast<XMLSize_t>(input.gcount());
        position += read;
        return read;
    }

    const XMLCh* getContentType() const override
    {
        return nullptr;
    }

private:
    std::istream& input;
    XMLFilePos position {0};
};

class XMLStreamSource: public InputSource
{
public:
    explicit XMLStreamSource(std::istream& input)
        : InputSource("(stream)")
        , input(input)
    {}

    BinInputStream* makeStream() const override
    {
        return new XMLStreamInput(input);
    }

private:
    std::istream& input;
};

/**
 * Custom error handler, stores errors and fatal errors,
 * That can then be retrieved using `getErrors`.
 */
class DOMTreeErrorReporter: public ErrorHandler
{
public:
    void warning(const SAXParseException& toCatch) override
    {
        (void)toCatch;  // Ignore all warnings.
    }
    void fatalError(const SAXParseException& toCatch) override
    {
        this->handleError(toCatch, "Fatal error");
    }
    void error(const SAXParseException& toCatch) override
    {
        this->handleError(toCatch, "Error");
    }
    void resetErrors() override
    {
        errors.clear();
    }

    std::vector<std::string> getErrors()
    {
        return errors;
    }

private:
    std::vector<std::string> errors;
    void handleError(const SAXParseException& toCatch, const std::string& errorType)
    {
        std::stringstream str;
        str << errorType << " at file \"" << toUTF8(toCatch.getSystemId()) << "\", line "
            << toCatch.getLineNumber() << ", column " << toCatch.getColumnNumber()
            << "\n   Message: " << toUTF8(toCatch.getMessage()) << "\n";
        errors.emplace_back(str.str());
    }
};


class DOMPrintErrorHandler: public DOMErrorHandler
{
public:
    DOMPrintErrorHandler() = default;
    ~DOMPrintErrorHandler() override = default;

    bool handleError(const DOMError& domError) override
    {
        // Display whatever error message passed from the serializer
        errors.emplace_back(toUTF8(domError.getMessage()));

        // Instructs the serializer to continue serialization if possible.
        return true;
    }
    void resetErrors()
    {
        errors.clear();
    }

    std::vector<std::string> getErrors()
    {
        return errors;
    }

    /* Unimplemented constructors and operators */
    DOMPrintErrorHandler(const DOMPrintErrorHandler&) = delete;
    DOMPrintErrorHandler(DOMPrintErrorHandler&&) = delete;
    void operator=(const DOMPrintErrorHandler&) = delete;
    void operator=(DOMPrintErrorHandler&&) = delete;

private:
    std::vector<std::string> errors;
};


std::unique_ptr<Base::XMLElement> toXMLElement(DOMNode* document)
{
    auto element = std::make_unique<Base::XMLElement>();
    if (!document) {
        return element;
    }
    element->tag = toUTF8(document->getNodeName());
    element->namespaceURI = toUTF8(document->getNamespaceURI());
    if (document->hasAttributes()) {
        DOMNamedNodeMap* attrs = document->getAttributes();
        for (XMLSize_t i = 0; i < attrs->getLength(); i++) {
            DOMNode* attr = attrs->item(i);
            element->attrs[toUTF8(attr->getNodeName())] = toUTF8(attr->getNodeValue());
            if (const auto* uri = attr->getNamespaceURI()) {
                element->attributeNamespaces[toUTF8(attr->getNodeName())] = toUTF8(uri);
            }
        }
    }

    const DOMNodeList* children = document->getChildNodes();
    for (XMLSize_t i = 0; i < children->getLength(); i++) {
        DOMNode* child = children->item(i);
        switch (child->getNodeType()) {
            case DOMNode::ELEMENT_NODE:
                element->children.emplace_back(::toXMLElement(child));
                break;
            case DOMNode::TEXT_NODE:
            case DOMNode::CDATA_SECTION_NODE:
                element->content += toUTF8(child->getNodeValue());
                break;
            default:
                break;
        }
    }
    return element;
}

void toDOMDocument(const Base::XMLElement& source, DOMElement* root)
{
    for (const auto& attr : source.attrs) {
        std::string_view uri;
        if (const auto it = source.attributeNamespaces.find(attr.first);
            it != source.attributeNamespaces.end()) {
            uri = it->second;
        }
        else if (attr.first == "xmlns" || attr.first.starts_with("xmlns:")) {
            uri = "http://www.w3.org/2000/xmlns/";
        }
        else if (attr.first.starts_with("xml:")) {
            uri = "http://www.w3.org/XML/1998/namespace";
        }
        const auto namespaceName = fromUTF8(uri);
        const auto colon = attr.first.find(':');
        const auto localName
            = std::string_view(attr.first).substr(colon == std::string::npos ? 0 : colon + 1);
        if (root->hasAttributeNS(namespaceName.c_str(), fromUTF8(localName).c_str())) {
            throw Base::XMLBaseException("Duplicate attribute namespace and local name");
        }
        root->setAttributeNS(
            namespaceName.c_str(),
            fromUTF8(attr.first).c_str(),
            fromUTF8(attr.second).c_str()
        );
    }
    if (!source.content.empty()) {
        root->setTextContent(fromUTF8(source.content).c_str());
    }
    for (const auto& child : source.children) {
        auto* childNode = root->getOwnerDocument()->createElementNS(
            fromUTF8(child->namespaceURI).c_str(),
            fromUTF8(child->tag).c_str()
        );
        root->appendChild(childNode);
        ::toDOMDocument(*child, childNode);
    }
}

std::unique_ptr<DOMDocument, XMLRelease<DOMDocument>> createDOMDocument(const Base::XMLElement& source)
{
    auto* impl = DOMImplementationRegistry::getDOMImplementation(fromUTF8("Core LS").c_str());
    if (source.tag.empty()) {
        throw Base::XMLBaseException("An XML document must have a root element name");
    }
    std::unique_ptr<DOMDocument, XMLRelease<DOMDocument>> document {
        impl->createDocument(fromUTF8(source.namespaceURI).c_str(), fromUTF8(source.tag).c_str(), nullptr)
    };
    toDOMDocument(source, document->getDocumentElement());
    return document;
}

void saveDocumentToTarget(DOMDocument* doc, XMLFormatTarget* myFormTarget)
{
    if (!doc) {
        return;
    }

    DOMImplementation* impl = DOMImplementationRegistry::getDOMImplementation(fromUTF8("LS").c_str());
    // Plug in our own error handler
    DOMPrintErrorHandler myErrorHandler;
    std::unique_ptr<DOMLSSerializer, XMLRelease<DOMLSSerializer>> serializer {
        static_cast<DOMImplementationLS*>(impl)->createLSSerializer()
    };
    std::unique_ptr<DOMLSOutput, XMLRelease<DOMLSOutput>> output {
        static_cast<DOMImplementationLS*>(impl)->createLSOutput()
    };
    DOMConfiguration* config = serializer->getDomConfig();

    config->setParameter(XMLUni::fgDOMErrorHandler, &myErrorHandler);

    // set feature if the serializer supports the feature/mode
    if (config->canSetParameter(XMLUni::fgDOMWRTSplitCdataSections, true)) {
        config->setParameter(XMLUni::fgDOMWRTSplitCdataSections, true);
    }

    if (config->canSetParameter(XMLUni::fgDOMWRTDiscardDefaultContent, true)) {
        config->setParameter(XMLUni::fgDOMWRTDiscardDefaultContent, true);
    }

    if (config->canSetParameter(XMLUni::fgDOMWRTFormatPrettyPrint, true)) {
        config->setParameter(XMLUni::fgDOMWRTFormatPrettyPrint, true);
    }

    output->setByteStream(myFormTarget);
    output->setEncoding(fromUTF8("UTF-8").c_str());
    if (!serializer->write(doc, output.get()) || !myErrorHandler.getErrors().empty()) {
        throw Base::XMLBaseException("Failed to serialize XML document");
    }
}

std::unique_ptr<Base::XMLElement> parseXMLSource(const InputSource& source)
{
    try {
        DOMTreeErrorReporter errReporter;
        // Xerces borrows the security manager; keep it alive until the parser is destroyed.
        SecurityManager securityManager;
        ExternalResourceBlocker resolver;
        XMLDocumentParser parser(securityManager, resolver);
        parser.setErrorHandler(&errReporter);
        parser.parse(source);

        const auto errors = errReporter.getErrors();
        if (!errors.empty()) {
            std::ostringstream message;
            message << "An error occurred during parsing: ";
            for (const auto& error : errors) {
                message << error << '\n';
            }
            throw Base::XMLBaseException(message.str());
        }

        auto* document = parser.getDocument();
        if (!document || !document->getDocumentElement()) {
            throw Base::XMLBaseException("Malformed document: Invalid document");
        }
        return toXMLElement(document->getDocumentElement());
    }
    catch (const XMLException& e) {
        throw Base::XMLBaseException(toUTF8(e.getMessage()));
    }
    catch (const SAXException& e) {
        throw Base::XMLBaseException(toUTF8(e.getMessage()));
    }
    catch (const DOMException& e) {
        throw Base::XMLBaseException(toUTF8(e.getMessage()));
    }
}
}  // namespace


namespace Base
{
std::string_view XMLElement::localName() const
{
    const auto colon = tag.find(':');
    return std::string_view(tag).substr(colon == std::string::npos ? 0 : colon + 1);
}

std::unique_ptr<XMLElement> XMLElement::clone() const
{
    auto result = std::make_unique<XMLElement>();

    result->tag = tag;
    result->namespaceURI = namespaceURI;
    result->attrs = attrs;
    result->attributeNamespaces = attributeNamespaces;
    result->content = content;

    result->children.reserve(children.size());

    for (const auto& child : children) {
        result->children.push_back(child->clone());
    }

    return result;
}

void InitializeXML()
{
    if (!xmlInitialized) {
        try {
            XMLPlatformUtils::Initialize();
        }
        catch (const XMLException&) {
            throw XMLBaseException("Failed to initialize XML backend");
        }
        xmlInitialized = true;
    }
}

void TerminateXML()
{
    if (xmlInitialized) {
        XMLPlatformUtils::Terminate();
        xmlInitialized = false;
    }
}

std::string EscapeXML(std::string_view input)
{
    std::string output;
    output.reserve(input.size());
    for (const char ch : input) {
        switch (ch) {
            case '&':
                output.append("&amp;");
                break;
            case '<':
                output.append("&lt;");
                break;
            case '>':
                output.append("&gt;");
                break;
            case '"':
                output.append("&quot;");
                break;
            case '\'':
                output.append("&apos;");
                break;
            default:
                output.push_back(ch);
                break;
        }
    }
    return output;
}

std::unique_ptr<XMLElement> ParseXMLBytes(std::string_view bytes, XMLParseMode mode)
{
    InitializeXML();
    // Keep repaired storage alive until parsing finishes. Sanitizing a complete byte
    // sequence avoids corrupting valid multibyte characters split across stream reads.
    std::string repaired;
    if (mode == XMLParseMode::LegacyUTF8) {
        repaired = sanitizeLegacyUTF8(bytes);
        bytes = repaired;
    }
    MemBufInputSource source(
        reinterpret_cast<const XMLByte*>(bytes.empty() ? "" : bytes.data()),
        bytes.size(),
        "(memory)"
    );
    if (mode == XMLParseMode::LegacyUTF8) {
        source.setEncoding(fromUTF8("UTF-8").c_str());
    }
    return parseXMLSource(source);
}

std::unique_ptr<XMLElement> ParseXMLStream(std::istream& input, XMLParseMode mode)
{
    InitializeXML();
    if (mode == XMLParseMode::LegacyUTF8) {
        XMLStreamInput stream(input);
        std::string bytes;
        XMLByte buffer[4096];
        while (const auto count = stream.readBytes(buffer, sizeof(buffer))) {
            bytes.append(reinterpret_cast<const char*>(buffer), count);
        }
        return ParseXMLBytes(bytes, mode);
    }
    const XMLStreamSource source(input);
    return parseXMLSource(source);
}

std::unique_ptr<XMLElement> ParseXMLFile(const fs::path& path, XMLParseMode mode)
{
    try {
        InitializeXML();
        if (mode == XMLParseMode::LegacyUTF8) {
            std::ifstream input(path, std::ios::binary);
            return ParseXMLStream(input, mode);
        }

#if defined(FC_OS_WIN32)
        std::wstring name = path.wstring();
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        LocalFileInputSource inputSource(reinterpret_cast<const XMLCh*>(name.c_str()));
#else
        LocalFileInputSource inputSource(fromUTF8(path.string()).c_str());
#endif

        return parseXMLSource(inputSource);
    }
    catch (const XMLException& e) {
        throw XMLBaseException {
            std::format("An error occurred during parsing: {}", toUTF8(e.getMessage()))
        };
    }
    catch (const DOMException& e) {
        throw XMLBaseException {
            std::format("A DOM error occurred during parsing. DOMException code: {}", e.code)
        };
    }
}

std::string SaveXMLToString(const XMLElement& xmlTree)
{
    try {
        InitializeXML();
        const auto document = createDOMDocument(xmlTree);
        MemBufFormatTarget target;
        ::saveDocumentToTarget(document.get(), &target);
        return {reinterpret_cast<const char*>(target.getRawBuffer()), target.getLen()};
    }
    catch (const XMLException& e) {
        throw XMLBaseException(toUTF8(e.getMessage()));
    }
    catch (const DOMException& e) {
        throw XMLBaseException(toUTF8(e.getMessage()));
    }
}

void SaveXMLToFile(const fs::path& path, const XMLElement& xmlTree)
{
    try {
        InitializeXML();

        const auto doc = createDOMDocument(xmlTree);

#ifdef FC_OS_WIN32
        std::wstring name = path.wstring();
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        LocalFileFormatTarget myFormTarget {reinterpret_cast<const XMLCh*>(name.c_str())};
#else
        LocalFileFormatTarget myFormTarget {LocalFileFormatTarget(path.string().c_str())};
#endif

        ::saveDocumentToTarget(doc.get(), &myFormTarget);
    }
    catch (XMLException& e) {
        throw Base::XMLBaseException {std::format(
            "An error occurred during creation of output transcoder. Msg is:\n{}\n",
            toUTF8(e.getMessage())
        )};
    }
    catch (const DOMException& e) {
        throw XMLBaseException(toUTF8(e.getMessage()));
    }
}

std::optional<std::vector<std::string>> CheckXMLDocument(
    const XMLElement& xmlTree,
    const std::string& xsdString
)
{
    try {
        InitializeXML();

        const auto doc = createDOMDocument(xmlTree);

        //
        // Plug in a format target to receive the resultant
        // XML stream from the serializer.
        //
        // LocalFileFormatTarget prints the resultant XML stream
        // to a file once it receives any thing from the serializer.
        //
        MemBufFormatTarget myFormTarget;
        ::saveDocumentToTarget(doc.get(), &myFormTarget);

        // Either use the file saved on disk or write the current XML into a buffer in memory
        MemBufInputSource xmlFile(myFormTarget.getRawBuffer(), myFormTarget.getLen(), "(memory)");

        // Either load the XSD file from disk or use the built-in string
        std::string xsdStr(xsdString);  // NOLINT
        MemBufInputSource xsdFile(
            reinterpret_cast<const XMLByte*>(xsdStr.c_str()),
            xsdStr.size(),
            "Schema.xsd"
        );

        DOMTreeErrorReporter errHandler;
        SecurityManager security;
        ExternalResourceBlocker resolver;
        XMLDocumentParser parser(security, resolver);
        parser.setErrorHandler(&errHandler);
        // loadGrammar() uses a separate schema scanner, bypassing doctypeDecl().
        // Check the supplied schema as XML first, before that scanner can process a DTD.
        parser.parse(xsdFile);
        if (parser.getErrorCount() > 0) {
            return std::vector<std::string> {"Grammar file cannot be loaded"};
        }
        Grammar* grammar = parser.loadGrammar(xsdFile, Grammar::SchemaGrammarType, true);
        if (!grammar || parser.getErrorCount() > 0) {
            return std::vector<std::string> {"Grammar file cannot be loaded"};
        }

        parser.useCachedGrammarInParse(true);
        parser.setLoadSchema(false);
        parser.setValidationScheme(XercesDOMParser::Val_Always);
        parser.setDoSchema(true);
        parser.parse(xmlFile);

        if (parser.getErrorCount() > 0) {
            std::stringstream str;
            str << "Unexpected XML structure detected: " << parser.getErrorCount();
            for (auto& err : errHandler.getErrors()) {
                str << err << "\n";
            }

            return std::vector<std::string> {str.str()};
        }
    }
    catch (XMLException& e) {
        return std::vector<std::string> {
            std::format("An error occurred while checking document: {}", toUTF8(e.getMessage()))
        };
    }
    catch (const DOMException& e) {
        return std::vector<std::string> {toUTF8(e.getMessage())};
    }
    catch (const SAXException& e) {
        return std::vector<std::string> {toUTF8(e.getMessage())};
    }
    catch (const XMLBaseException& e) {
        return std::vector<std::string> {e.what()};
    }
    return std::nullopt;
}

}  // namespace Base
