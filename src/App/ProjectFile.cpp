// SPDX-License-Identifier: LGPL-2.1-or-later
// SPDX-FileCopyrightText: 2024 Werner Mayer
// SPDX-FileNotice: Part of the FreeCAD project.

/******************************************************************************
 *                                                                            *
 *   FreeCAD is free software: you can redistribute it and/or modify          *
 *   it under the terms of the GNU Lesser General Public License as           *
 *   published by the Free Software Foundation, either version 2.1            *
 *   of the License, or (at your option) any later version.                   *
 *                                                                            *
 *   FreeCAD is distributed in the hope that it will be useful,               *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty              *
 *   of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.                  *
 *   See the GNU Lesser General Public License for more details.              *
 *                                                                            *
 *   You should have received a copy of the GNU Lesser General Public         *
 *   License along with FreeCAD. If not, see https://www.gnu.org/licenses     *
 *                                                                            *
 ******************************************************************************/


#include <vector>

#include <zipios++/zipios-config.h>
#include <zipios++/zipfile.h>
#include <zipios++/zipinputstream.h>
#include <zipios++/zipoutputstream.h>
#include <zipios++/meta-iostreams.h>

#include "ProjectFile.h"
#include "DocumentObject.h"
#include "Property.h"
#include "PropertyContainer.h"
#include <Base/Exception.h>
#include <Base/FileInfo.h>
#include <Base/Reader.h>
#include <Base/Writer.h>
#include <Base/Stream.h>
#include <Base/Uuid.h>
#include <Base/XMLParser.h>

using namespace App;

namespace
{

class ZipTools
{
public:
    static std::unique_ptr<zipios::ZipFile> open(const std::string& file)
    {
        std::unique_ptr<zipios::ZipFile> project;
        try {
            project = std::make_unique<zipios::ZipFile>(file);
            if (!project->isValid()) {
                project.reset();
            }
        }
        catch (const std::exception&) {
        }

        return project;
    }
};

std::map<std::string, std::string> initMap()
{
    // clang-format off
    std::map<std::string, std::string> propMap = {{"Comment", ""},
                                                  {"Company", ""},
                                                  {"CreatedBy", ""},
                                                  {"CreationDate", ""},
                                                  {"Label", ""},
                                                  {"LastModifiedBy", ""},
                                                  {"LastModifiedDate", ""},
                                                  {"License", ""},
                                                  {"LicenseURL", ""},
                                                  {"Uid", ""}};
    return propMap;
    // clang-format on
}

const std::string* attribute(const Base::XMLElement* element, const char* name)
{
    if (!element) {
        return nullptr;
    }
    const auto it = element->attrs.find(name);
    return it != element->attrs.end() ? &it->second : nullptr;
}

std::string readValue(const Base::XMLElement* node)
{
    if (node && !node->children.empty()) {
        if (const auto* value = attribute(node->children.front().get(), "value")) {
            return *value;
        }
    }

    return {};
}

struct ElementRef
{
    const Base::XMLElement* element;
    const Base::XMLElement* parent;
};
using ElementList = std::vector<ElementRef>;

void collectDescendants(const Base::XMLElement* node, const char* tag, ElementList& elements)
{
    for (const auto& child : node->children) {
        if (child->tag == tag) {
            elements.push_back({child.get(), node});
        }
        collectDescendants(child.get(), tag, elements);
    }
}

ElementList descendantElements(const Base::XMLElement* node, const char* tag)
{
    ElementList elements;
    collectDescendants(node, tag, elements);
    return elements;
}

ElementList documentElements(const Base::XMLElement* root, const char* tag)
{
    ElementList elements;
    if (root->tag == tag) {
        elements.push_back({root, nullptr});
    }
    collectDescendants(root, tag, elements);
    return elements;
}

void setMetadata(ProjectFile::Metadata& metadata, const std::map<std::string, std::string>& propMap)
{
    metadata.comment = propMap.at("Comment");
    metadata.company = propMap.at("Company");
    metadata.createdBy = propMap.at("CreatedBy");
    metadata.creationDate = propMap.at("CreationDate");
    metadata.label = propMap.at("Label");
    metadata.lastModifiedBy = propMap.at("LastModifiedBy");
    metadata.lastModifiedDate = propMap.at("LastModifiedDate");
    metadata.license = propMap.at("License");
    metadata.licenseURL = propMap.at("LicenseURL");
    metadata.uuid = propMap.at("Uid");
}

class DocumentMetadata
{
public:
    explicit DocumentMetadata(const Base::XMLElement* xmlDocument)
        : xmlDocument {xmlDocument}
    {}

    ProjectFile::Metadata getMetadata() const
    {
        return metadata;
    }

    void readXML()
    {
        readProgramVersion();

        std::map<std::string, std::string> propMap = initMap();
        const auto nodes = descendantElements(xmlDocument, "Properties");
        // There should only ever be 1 <Properties> node
        if (!nodes.empty()) {
            const auto propList = descendantElements(nodes.front().element, "Property");
            for (const auto& propNode : propList) {
                readProperty(propNode.element, propMap);
            }
        }

        setMetadata(metadata, propMap);
    }

private:
    void readProgramVersion()
    {
        if (const auto* value = attribute(xmlDocument, "ProgramVersion")) {
            metadata.programVersion = *value;
        }
    }

    static void readProperty(const Base::XMLElement* propNode, std::map<std::string, std::string>& propMap)
    {
        if (const auto* name = attribute(propNode, "name")) {
            auto it = propMap.find(*name);
            if (it != propMap.end()) {
                it->second = readValue(propNode);
            }
        }
    }

private:
    const Base::XMLElement* xmlDocument;
    ProjectFile::Metadata metadata;
};

class MetadataParser
{
public:
    explicit MetadataParser(ProjectFile::Metadata& metadata)
        : metadata {metadata}
        , propMap {initMap()}
    {}

    void readXML(const Base::XMLElement& root)
    {
        readElement(root, nullptr);
        setMetadata(metadata, propMap);
    }

private:
    bool readElement(const Base::XMLElement& node, const Base::XMLElement* parent)
    {
        // This is the node after the 'Properties' element of the document.
        if (node.tag == "Objects") {
            return false;
        }

        if (node.tag == "Property") {
            if (const auto* name = attribute(&node, "name")) {
                auto it = propMap.find(*name);
                if (it != propMap.end()) {
                    currentProperty = *name;
                }
                else {
                    currentProperty.clear();
                }
            }
        }

        if (node.tag == "String" && !currentProperty.empty()) {
            propMap[currentProperty] = readValue(parent);
            currentProperty.clear();
        }

        for (const auto& child : node.children) {
            if (!readElement(*child, &node)) {
                return false;
            }
        }
        return true;
    }

private:
    ProjectFile::Metadata& metadata;
    std::map<std::string, std::string> propMap;
    std::string currentProperty;
};
}  // namespace

ProjectFile::ProjectFile() = default;

ProjectFile::ProjectFile(std::string zipArchive)
    : stdFile(std::move(zipArchive))
{}

ProjectFile::~ProjectFile() = default;

void ProjectFile::setProjectFile(const std::string& zipArchive)
{
    stdFile = zipArchive;
    xmlDocument.reset();
}

bool ProjectFile::loadDocument()
{
    if (xmlDocument) {
        return true;  // already loaded
    }

    auto project = ZipTools::open(stdFile);
    if (!project) {
        return false;
    }

    std::unique_ptr<std::istream> str(project->getInputStream("Document.xml"));
    if (str) {
        try {
            // FCStd input historically repaired malformed UTF-8.
            xmlDocument = Base::ParseXMLStream(*str, Base::XMLParseMode::LegacyUTF8);
            return true;
        }
        catch (const Base::XMLBaseException&) {
            return false;
        }
    }

    return false;
}

ProjectFile::Metadata ProjectFile::parseMetadata() const
{
    auto project = ZipTools::open(stdFile);
    if (!project) {
        return {};
    }

    ProjectFile::Metadata meta;
    std::unique_ptr<std::istream> str(project->getInputStream("Document.xml"));
    if (str) {
        try {
            auto document = Base::ParseXMLStream(*str, Base::XMLParseMode::LegacyUTF8);
            MetadataParser parser(meta);
            parser.readXML(*document);
        }
        catch (const Base::XMLBaseException&) {
            // Do nothing
        }
    }

    return meta;
}

ProjectFile::Metadata ProjectFile::getMetadata() const
{
    if (!xmlDocument) {
        return parseMetadata();
    }

    DocumentMetadata reader(xmlDocument.get());
    reader.readXML();
    return reader.getMetadata();
}

std::list<ProjectFile::Object> ProjectFile::getObjects() const
{
    std::list<Object> names;
    if (!xmlDocument) {
        return names;
    }

    const auto nodes = documentElements(xmlDocument.get(), "Objects");
    for (const auto& node : nodes) {
        const auto objectList = descendantElements(node.element, "Object");
        for (const auto& object : objectList) {
            const auto* objectNode = object.element;
            const auto* typeAttr = attribute(objectNode, "type");
            const auto* nameAttr = attribute(objectNode, "name");
            if (typeAttr && nameAttr) {
                Object obj;
                obj.name = *nameAttr;
                obj.type = Base::Type::fromName(typeAttr->c_str());
                names.push_back(obj);
            }
        }
    }

    return names;
}

std::list<std::string> ProjectFile::getObjectsOfType(const Base::Type& typeId) const
{
    std::list<std::string> names;
    if (!xmlDocument) {
        return names;
    }

    const auto nodes = documentElements(xmlDocument.get(), "Objects");
    for (const auto& node : nodes) {
        const auto objectList = descendantElements(node.element, "Object");
        for (const auto& object : objectList) {
            const auto* objectNode = object.element;
            const auto* typeAttr = attribute(objectNode, "type");
            const auto* nameAttr = attribute(objectNode, "name");
            if (typeAttr && nameAttr) {
                if (Base::Type::fromName(typeAttr->c_str()) == typeId) {
                    names.emplace_back(*nameAttr);
                }
            }
        }
    }

    return names;
}

bool ProjectFile::restoreObject(const std::string& name, App::PropertyContainer* obj, bool verbose)
{
    Base::FileInfo fi(stdFile);
    Base::ifstream file(fi, std::ios::in | std::ios::binary);

    zipios::ZipInputStream zipstream(file);
    Base::XMLReader reader(stdFile.c_str(), zipstream);
    reader.setVerbose(verbose);

    if (!reader.isValid()) {
        return false;
    }

    // skip document properties
    reader.readElement("Properties");
    reader.readEndElement("Properties");

    // skip objects
    reader.readElement("Objects");
    reader.readEndElement("Objects");

    reader.readElement("ObjectData");
    long Cnt = reader.getAttribute<long>("Count");
    for (long i = 0; i < Cnt; i++) {
        reader.readElement("Object");
        std::string nameAttr = reader.getAttribute<const char*>("name");

        if (nameAttr == name) {
            // obj->StatusBits.set(4);
            obj->Restore(reader);
            // obj->StatusBits.reset(4);
        }
        reader.readEndElement("Object");
    }
    reader.readEndElement("ObjectData");

    reader.readFiles(zipstream);

    return true;
}

Base::Type ProjectFile::getTypeId(const std::string& name) const
{
    // <Objects Count="1">
    //   <Object type="Mesh::MeshFeature" name="Mesh" />
    // <Objects/>
    if (!xmlDocument) {
        return Base::Type::BadType;
    }

    const auto nodes = documentElements(xmlDocument.get(), "Objects");
    for (const auto& node : nodes) {
        const auto objectList = descendantElements(node.element, "Object");
        for (const auto& object : objectList) {
            const auto* objectNode = object.element;
            const auto* typeAttr = attribute(objectNode, "type");
            const auto* nameAttr = attribute(objectNode, "name");
            if (typeAttr && nameAttr && name == *nameAttr) {
                return Base::Type::fromName(typeAttr->c_str());
            }
        }
    }

    return Base::Type::BadType;
}

std::list<ProjectFile::PropertyFile> ProjectFile::getPropertyFiles(const std::string& name) const
{
    // <ObjectData Count="1">
    //   <Object name="Mesh">
    //     <Properties Count="1">
    //       <Property name="Mesh" type="Mesh::PropertyMeshKernel">
    //         <Mesh file="MeshKernel.bms"/>
    //       <Property/>
    //     <Properties/>
    //   <Object/>
    // <ObjectData/>
    if (!xmlDocument) {
        return {};
    }

    std::list<PropertyFile> files;
    const auto nodes = documentElements(xmlDocument.get(), "ObjectData");
    for (const auto& node : nodes) {
        const auto objectList = descendantElements(node.element, "Object");
        for (const auto& object : objectList) {
            const auto* objectNode = object.element;
            const auto* nameAttr = attribute(objectNode, "name");
            if (nameAttr && name == *nameAttr) {
                // now go recursively through the sub-tree (i.e. the properties) and collect
                // every file attribute
                findFiles(objectNode, object.parent, files);
                break;
            }
        }
    }
    return files;
}

void ProjectFile::findFiles(
    const Base::XMLElement* node,
    const Base::XMLElement* parent,
    std::list<ProjectFile::PropertyFile>& files
) const
{
    if (const auto* fileAttr = attribute(node, "file")) {
        ProjectFile::PropertyFile prop;
        if (const auto* nameAttr = attribute(parent, "name")) {
            prop.name = *nameAttr;
        }
        if (const auto* typeAttr = attribute(parent, "type")) {
            prop.type = Base::Type::fromName(typeAttr->c_str());
        }

        prop.file = *fileAttr;
        files.push_back(prop);
    }

    for (const auto& child : node->children) {
        findFiles(child.get(), node, files);
    }
}

bool ProjectFile::containsFile(const std::string& name) const
{
    zipios::ZipFile project(stdFile);
    auto entry = project.getEntry(name);
    return entry != nullptr;
}

uint32_t ProjectFile::sizeOfFile(const std::string& name) const
{
    zipios::ZipFile project(stdFile);
    auto entry = project.getEntry(name);
    return entry == nullptr ? 0 : entry->getSize();
}

std::list<std::string> ProjectFile::getInputFiles(const std::string& name) const
{
    // <ObjectData Count="1">
    //   <Object name="Mesh">
    //     <Properties Count="1">
    //       <Property name="Mesh" type="Mesh::PropertyMeshKernel">
    //         <Mesh file="MeshKernel.bms"/>
    //       <Property/>
    //     <Properties/>
    //   <Object/>
    // <ObjectData/>
    if (!xmlDocument) {
        return {};
    }

    std::list<std::string> files;
    const auto nodes = documentElements(xmlDocument.get(), "ObjectData");
    for (const auto& node : nodes) {
        const auto objectList = descendantElements(node.element, "Object");
        for (const auto& object : objectList) {
            const auto* objectNode = object.element;
            const auto* nameAttr = attribute(objectNode, "name");
            if (nameAttr && name == *nameAttr) {
                // now go recursively through the sub-tree (i.e. the properties) and collect
                // every file attribute
                findFiles(objectNode, files);
                break;
            }
        }
    }
    return files;
}

void ProjectFile::findFiles(const Base::XMLElement* node, std::list<std::string>& files) const
{
    if (const auto* fileAttr = attribute(node, "file")) {
        files.emplace_back(*fileAttr);
    }

    for (const auto& child : node->children) {
        findFiles(child.get(), files);
    }
}

std::string ProjectFile::extractInputFile(const std::string& name)
{
    zipios::ZipFile project(stdFile);
    std::unique_ptr<std::istream> str(project.getInputStream(name));
    if (str) {
        // write it to a tmp. file as writing to the string stream
        // might take too long
        Base::FileInfo fi(Base::FileInfo::getTempFileName());
        Base::ofstream file(fi, std::ios::out | std::ios::binary);
        std::streambuf* buf = file.rdbuf();
        (*str) >> buf;
        file.flush();
        file.close();
        return fi.filePath();
    }

    return {};
}

void ProjectFile::readInputFile(const std::string& name, std::ostream& str)
{
    Base::FileInfo fi(extractInputFile(name));
    if (fi.exists()) {
        Base::ifstream file(fi, std::ios::in | std::ios::binary);
        file >> str.rdbuf();
        file.close();
        fi.deleteFile();
    }
}

// Read the given input file from the zip directly into the given stream (not using a temporary
// file)
void ProjectFile::readInputFileDirect(const std::string& name, std::ostream& str) const
{
    zipios::ZipFile project(stdFile);
    std::unique_ptr<std::istream> istr(project.getInputStream(name));
    if (istr) {
        *istr >> str.rdbuf();
    }
}

std::string ProjectFile::replaceInputFile(const std::string& name, std::istream& inp)
{
    // create a new zip file with the name '<zipfile>.<uuid>'
    std::string uuid = Base::Uuid::createUuid();
    std::string fn = stdFile;
    fn += ".";
    fn += uuid;
    Base::FileInfo tmp(fn);
    Base::ofstream newZip(tmp, std::ios::out | std::ios::binary);

    // standard compression
    const int compressionLevel = 6;
    zipios::ZipOutputStream outZip(newZip);
    outZip.setComment("FreeCAD Document");
    outZip.setLevel(compressionLevel);

    // open the original zip file
    zipios::ZipFile project(stdFile);
    zipios::ConstEntries files = project.entries();
    for (const auto& it : files) {
        std::string file = it->getFileName();
        outZip.putNextEntry(file);
        if (file == name) {
            inp >> outZip.rdbuf();
        }
        else {
            std::unique_ptr<std::istream> str(project.getInputStream(file));
            if (str) {
                *str >> outZip.rdbuf();
            }
        }
    }

    project.close();
    outZip.close();
    newZip.close();

    return fn;
}

std::string ProjectFile::replaceInputFiles(const std::map<std::string, std::istream*>& inp)
{
    // create a new zip file with the name '<zipfile>.<uuid>'
    std::string uuid = Base::Uuid::createUuid();
    std::string fn = stdFile;
    fn += ".";
    fn += uuid;
    Base::FileInfo tmp(fn);
    Base::ofstream newZip(tmp, std::ios::out | std::ios::binary);

    // standard compression
    const int compressionLevel = 6;
    zipios::ZipOutputStream outZip(newZip);
    outZip.setComment("FreeCAD Document");
    outZip.setLevel(compressionLevel);

    // open the original zip file
    zipios::ZipFile project(stdFile);
    zipios::ConstEntries files = project.entries();
    for (const auto& it : files) {
        std::string file = it->getFileName();
        outZip.putNextEntry(file);

        auto jt = inp.find(file);
        if (jt != inp.end()) {
            *jt->second >> outZip.rdbuf();
        }
        else {
            std::unique_ptr<std::istream> str(project.getInputStream(file));
            if (str) {
                *str >> outZip.rdbuf();
            }
        }
    }

    project.close();
    outZip.close();
    newZip.close();

    return fn;
}

std::string ProjectFile::replacePropertyFiles(const std::map<std::string, App::Property*>& props)
{
    // create a new zip file with the name '<zipfile>.<uuid>'
    std::string uuid = Base::Uuid::createUuid();
    std::string fn = stdFile;
    fn += ".";
    fn += uuid;
    Base::FileInfo tmp(fn);
    Base::ofstream newZip(tmp, std::ios::out | std::ios::binary);

    // open extra scope
    {
        // standard compression
        const int compressionLevel = 6;
        Base::ZipWriter writer(newZip);
        writer.setComment("FreeCAD Document");
        writer.setLevel(compressionLevel);

        // open the original zip file
        zipios::ZipFile project(stdFile);
        zipios::ConstEntries files = project.entries();
        for (const auto& it : files) {
            std::string file = it->getFileName();
            writer.putNextEntry(file.c_str());

            auto jt = props.find(file);
            if (jt != props.end()) {
                jt->second->SaveDocFile(writer);
            }
            else {
                std::unique_ptr<std::istream> str(project.getInputStream(file));
                if (str) {
                    *str >> writer.Stream().rdbuf();
                }
            }
        }
        project.close();
    }

    return fn;
}

bool ProjectFile::replaceProjectFile(const std::string& name, bool keepfile)
{
    std::string uuid = Base::Uuid::createUuid();
    std::string fn = stdFile;
    fn += ".";
    fn += uuid;

    // Now rename the original file to something unique
    Base::FileInfo orig(stdFile);
    if (!orig.renameFile(fn.c_str())) {
        return false;
    }
    orig.setFile(fn);

    // rename the tmp.file to the original file name
    Base::FileInfo other(name);
    if (!other.renameFile(stdFile.c_str())) {
        return false;
    }

    // and delete the renamed original file.
    if (!keepfile) {
        if (!orig.deleteFile()) {
            return false;
        }
    }

    return true;
}
