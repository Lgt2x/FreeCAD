// SPDX-License-Identifier: LGPL-2.1-or-later

#include "XMLParser.h"

#include <algorithm>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>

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
#include <xercesc/util/XMLException.hpp>
#include <xercesc/util/XMLUni.hpp>
#include <xercesc/util/XercesDefs.hpp>
#include <xercesc/util/XercesVersion.hpp>


#include "Exception.h"

using namespace XERCES_CPP_NAMESPACE;

namespace
{

bool xmlInitialized {false};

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
    return {converted.str(), converted.length()};
}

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
    if (document->hasAttributes()) {
        DOMNamedNodeMap* attrs = document->getAttributes();
        for (XMLSize_t i = 0; i < attrs->getLength(); i++) {
            DOMNode* attr = attrs->item(i);
            element->attrs[toUTF8(attr->getNodeName())] = toUTF8(attr->getNodeValue());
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
        root->setAttribute(fromUTF8(attr.first).c_str(), fromUTF8(attr.second).c_str());
    }
    if (!source.content.empty()) {
        root->setTextContent(fromUTF8(source.content).c_str());
    }
    for (const auto& child : source.children) {
        auto* childNode = root->getOwnerDocument()->createElement(fromUTF8(child->tag).c_str());
        root->appendChild(childNode);
        ::toDOMDocument(*child, childNode);
    }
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
        securityManager.setEntityExpansionLimit(0);
        XercesDOMParser parser;
        parser.setDisableDefaultEntityResolution(true);
        parser.setLoadExternalDTD(false);
        parser.setSecurityManager(&securityManager);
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
std::unique_ptr<XMLElement> XMLElement::clone() const
{
    auto result = std::make_unique<XMLElement>();

    result->tag = tag;
    result->attrs = attrs;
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

std::unique_ptr<XMLElement> ParseXMLBytes(std::string_view bytes)
{
    InitializeXML();
    const MemBufInputSource source(
        reinterpret_cast<const XMLByte*>(bytes.empty() ? "" : bytes.data()),
        bytes.size(),
        "(memory)"
    );
    return parseXMLSource(source);
}

std::unique_ptr<XMLElement> ParseXMLStream(std::istream& input)
{
    InitializeXML();
    const XMLStreamSource source(input);
    return parseXMLSource(source);
}

std::unique_ptr<XMLElement> ParseXMLFile(const fs::path& path)
{
    try {
        InitializeXML();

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
        auto* impl = DOMImplementationRegistry::getDOMImplementation(fromUTF8("Core LS").c_str());
        std::unique_ptr<DOMDocument, XMLRelease<DOMDocument>> document {
            impl->createDocument(nullptr, fromUTF8(xmlTree.tag).c_str(), nullptr)
        };
        toDOMDocument(xmlTree, document->getDocumentElement());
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

        DOMImplementation* impl = DOMImplementationRegistry::getDOMImplementation(
            fromUTF8("Core LS").c_str()
        );
        std::unique_ptr<DOMDocument, XMLRelease<DOMDocument>> doc {
            impl->createDocument(nullptr, fromUTF8(xmlTree.tag).c_str(), nullptr)
        };
        DOMElement* root = doc->getDocumentElement();

        ::toDOMDocument(xmlTree, root);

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

        DOMImplementation* impl = DOMImplementationRegistry::getDOMImplementation(
            fromUTF8("Core LS").c_str()
        );
        std::unique_ptr<DOMDocument, XMLRelease<DOMDocument>> doc {
            impl->createDocument(nullptr, fromUTF8(xmlTree.tag).c_str(), nullptr)
        };
        DOMElement* root = doc->getDocumentElement();

        ::toDOMDocument(xmlTree, root);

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

        XercesDOMParser parser;
        Grammar* grammar = parser.loadGrammar(xsdFile, Grammar::SchemaGrammarType, true);
        if (!grammar) {
            return std::vector<std::string> {"Grammar file cannot be loaded"};
        }

        parser.setExternalNoNamespaceSchemaLocation("Schema.xsd");
        parser.cacheGrammarFromParse(true);
        parser.setValidationScheme(XercesDOMParser::Val_Auto);
        parser.setDoNamespaces(true);
        parser.setDoSchema(true);
        parser.setDisableDefaultEntityResolution(true);

        DOMTreeErrorReporter errHandler;
        parser.setErrorHandler(&errHandler);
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
    catch (const XMLBaseException& e) {
        return std::vector<std::string> {e.what()};
    }
    return std::nullopt;
}

}  // namespace Base
