// SPDX-License-Identifier: LGPL-2.1-or-later

/***************************************************************************
 *   Copyright (c) 2022 Werner Mayer <wmayer[at]users.sourceforge.net>     *
 *                                                                         *
 *   This file is part of the FreeCAD CAx development system.              *
 *                                                                         *
 *   This library is free software; you can redistribute it and/or         *
 *   modify it under the terms of the GNU Library General Public           *
 *   License as published by the Free Software Foundation; either          *
 *   version 2 of the License, or (at your option) any later version.      *
 *                                                                         *
 *   This library  is distributed in the hope that it will be useful,      *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU Library General Public License for more details.                  *
 *                                                                         *
 *   You should have received a copy of the GNU Library General Public     *
 *   License along with this library; see the file COPYING.LIB. If not,    *
 *   write to the Free Software Foundation, Inc., 59 Temple Place,         *
 *   Suite 330, Boston, MA  02111-1307, USA                                *
 *                                                                         *
 ***************************************************************************/

#include <boost/tokenizer.hpp>
#include <memory>
#include <numeric>
#include <ostream>
#include <sstream>


#include "Core/MeshIO.h"
#include "Core/MeshKernel.h"
#include <Base/Exception.h>
#include <Base/XMLParser.h>
#include <Base/ZipHeader.h>
#include <zipios++/zipfile.h>

#include "Reader3MF.h"


using namespace MeshCore;

namespace
{
using ElementList = std::vector<const Base::XMLElement*>;

void collectElements(const Base::XMLElement& element, const char* tag, ElementList& elements, bool includeSelf)
{
    if (includeSelf && element.tag == tag) {
        elements.push_back(&element);
    }
    for (const auto& child : element.children) {
        collectElements(*child, tag, elements, true);
    }
}

ElementList findElements(const Base::XMLElement* element, const char* tag, bool includeSelf = false)
{
    ElementList elements;
    if (element) {
        collectElements(*element, tag, elements, includeSelf);
    }
    return elements;
}

const std::string* findAttribute(const Base::XMLElement& element, const char* name)
{
    const auto it = element.attrs.find(name);
    return it != element.attrs.end() ? &it->second : nullptr;
}
}  // namespace

Reader3MF::Reader3MF(std::istream& str)
{
    file = std::make_unique<zipios::ZipHeader>(str);
    if (file->isValid()) {
        zip.reset(file->getInputStream("3D/3dmodel.model"));
    }
}

Reader3MF::Reader3MF(const std::string& filename)
{
    file = std::make_unique<zipios::ZipFile>(filename);
    if (file->isValid()) {
        zip.reset(file->getInputStream("3D/3dmodel.model"));
    }
}

Reader3MF::~Reader3MF() = default;

std::vector<int> Reader3MF::GetMeshIds() const
{
    std::vector<int> ids(meshes.size());
    std::iota(ids.begin(), ids.end(), 0);
    return ids;
}

bool Reader3MF::Load()
{
    try {
        return TryLoad();
    }
    catch (const std::exception&) {
        return false;
    }
}

bool Reader3MF::TryLoad()
{
    if (!zip) {
        return false;
    }
    if (LoadModel(*zip)) {
        return true;
    }

    return LoadMeshFromComponents();
}

bool Reader3MF::LoadModel(std::istream& str)
{
    Component comp;
    comp.path = "3dmodel.model";
    return LoadModel(str, comp);
}

bool Reader3MF::LoadModel(std::istream& str, const Component& comp)
{
    try {
        return TryLoadModel(str, comp);
    }
    catch (const Base::XMLBaseException&) {
        return false;
    }
}

bool Reader3MF::TryLoadModel(std::istream& str, const Component& comp)
{
    if (!str) {
        return false;
    }

    // Preserve legacy malformed UTF-8 recovery for 3MF streams.
    auto xmlDocument = Base::ParseXMLStream(str, Base::XMLParseMode::LegacyUTF8);
    return LoadModel(*xmlDocument, comp);
}

bool Reader3MF::LoadModel(const Base::XMLElement& xmlDocument, const Component& comp)
{
    const auto nodes = findElements(&xmlDocument, "model", true);
    if (!nodes.empty()) {
        return LoadResourcesAndBuild(nodes.front(), comp);
    }

    return false;
}

bool Reader3MF::LoadResourcesAndBuild(const Base::XMLElement* node, const Component& comp)
{
    bool resource = LoadResources(findElements(node, "resources"), comp);
    bool build = LoadBuild(findElements(node, "build"));

    if (components.empty()) {
        LoadBuildObject(findElements(node, "build"));
    }

    return (resource && build);
}

bool Reader3MF::LoadResources(const XMLElementList& nodes, const Component& comp)
{
    if (nodes.empty()) {
        return false;
    }

    const auto* node = nodes.front();
    return LoadObject(findElements(node, "object"), comp);
}

bool Reader3MF::LoadBuild(const XMLElementList& nodes)
{
    if (nodes.empty()) {
        return false;
    }

    const auto* node = nodes.front();
    return LoadItems(findElements(node, "item"));
}

bool Reader3MF::LoadBuildObject(const XMLElementList& nodes)
{
    if (nodes.empty()) {
        return false;
    }

    const auto* node = nodes.front();
    return LoadBuildItems(findElements(node, "item"));
}

bool Reader3MF::LoadItems(const XMLElementList& nodes)
{
    for (const auto* itemNode : nodes) {
        LoadItem(*itemNode);
    }

    return true;
}

void Reader3MF::LoadItem(const Base::XMLElement& itemNode)
{
    const auto* idAttr = findAttribute(itemNode, "objectid");
    if (idAttr) {
        int idValue = std::stoi(*idAttr);

        const auto* transformAttr = findAttribute(itemNode, "transform");
        if (transformAttr) {
            std::optional<Base::Matrix4D> mat = ReadTransform(transformAttr);
            if (mat) {
                auto it = std::find_if(meshes.begin(), meshes.end(), [idValue](const auto& element) {
                    return element.objectId == idValue;
                });
                if (it != meshes.end()) {
                    it->transform = mat.value();
                }

                auto jt = std::find_if(
                    components.begin(),
                    components.end(),
                    [idValue](const Component& comp) { return comp.id == idValue; }
                );
                if (jt != components.end()) {
                    jt->transform = mat.value();
                }
            }
        }
    }
}

bool Reader3MF::LoadBuildItems(const XMLElementList& nodes)
{
    for (const auto* itemNode : nodes) {
        LoadBuildItem(*itemNode);
    }

    // Call LoadMeshFromComponents in TryLoad()
    return false;
}

void Reader3MF::LoadBuildItem(const Base::XMLElement& itemNode)
{
    LoadComponent(itemNode, 1);
}

std::optional<Base::Matrix4D> Reader3MF::ReadTransform(const std::string* transformAttr)
{
    constexpr const std::size_t numEntries = 12;
    using Pos2d = std::array<std::array<int, 2>, numEntries>;
    // clang-format off
    static Pos2d pos = {{
        {0, 0}, {1, 0}, {2, 0},
        {0, 1}, {1, 1}, {2, 1},
        {0, 2}, {1, 2}, {2, 2},
        {0, 3}, {1, 3}, {2, 3}
    }};
    // clang-format on

    if (transformAttr) {
        boost::char_separator<char> sep(" ,");
        boost::tokenizer<boost::char_separator<char>> tokens(*transformAttr, sep);
        std::vector<std::string> token_results;
        token_results.assign(tokens.begin(), tokens.end());
        if (token_results.size() == numEntries) {
            Base::Matrix4D mat;
            // NOLINTBEGIN
            int index = 0;
            for (const auto& it : pos) {
                auto [r, c] = it;
                mat[r][c] = std::stod(token_results[index++]);
            }
            // NOLINTEND
            return mat;
        }
    }
    return {};
}

bool Reader3MF::LoadObject(const XMLElementList& nodes, const Component& comp)
{
    for (const auto* objectNode : nodes) {
        const auto* idAttr = findAttribute(*objectNode, "id");
        if (idAttr) {
            int id = std::stoi(*idAttr);
            std::string name;
            if (const auto* nameAttr = findAttribute(*objectNode, "name")) {
                name = *nameAttr;
            }
            const auto meshNode = findElements(objectNode, "mesh");
            if (!meshNode.empty()) {
                LoadMesh(meshNode, id, comp, name);
            }
            else if (comp.objectId < 0) {
                const auto compNode = findElements(objectNode, "components");
                LoadComponents(compNode, id);
            }
        }
    }

    return (!meshes.empty());
}

bool Reader3MF::LoadMeshFromComponents()
{
    for (const auto& it : components) {
        std::string path = it.path.substr(1);
        zip.reset(file->getInputStream(path));
        LoadModel(*zip, it);
    }

    return (!meshes.empty());
}

void Reader3MF::LoadComponents(const XMLElementList& nodes, int id)
{
    for (const auto* objectNode : nodes) {
        const auto compNode = findElements(objectNode, "component");
        if (!compNode.empty()) {
            LoadComponent(compNode, id);
        }
    }
}

void Reader3MF::LoadComponent(const XMLElementList& nodes, int id)
{
    for (const auto* compNode : nodes) {
        LoadComponent(*compNode, id);
    }
}

void Reader3MF::LoadComponent(const Base::XMLElement& element, int id)
{
    auto validComponent = [](const Component& comp) {
        return (comp.id > 0 && comp.objectId >= 0 && !comp.path.empty());
    };

    Component component;
    component.id = id;
    if (const auto* pathAttr = findAttribute(element, "p:path")) {
        component.path = *pathAttr;
    }
    if (const auto* idAttr = findAttribute(element, "objectid")) {
        component.objectId = std::stoi(*idAttr);
    }
    if (const auto* transformAttr = findAttribute(element, "transform")) {
        std::optional<Base::Matrix4D> mat = ReadTransform(transformAttr);
        if (mat) {
            component.transform = mat.value();
        }
    }
    if (validComponent(component)) {
        components.push_back(component);
    }
}

void Reader3MF::LoadMesh(const XMLElementList& nodes, int id, const Component& comp, const std::string& name)
{
    for (const auto* node : nodes) {
        MeshPointArray points;
        MeshFacetArray facets;
        LoadVertices(findElements(node, "vertices"), points);
        LoadTriangles(findElements(node, "triangles"), facets);

        MeshCleanup meshCleanup(points, facets);
        meshCleanup.RemoveInvalids();
        MeshPointFacetAdjacency meshAdj(points.size(), facets);
        meshAdj.SetFacetNeighbourhood();

        MeshKernelAndTransform kernelTrsf;
        kernelTrsf.transform = comp.transform;
        kernelTrsf.kernel.Adopt(points, facets);
        kernelTrsf.name = name;
        kernelTrsf.objectId = id;
        meshes.push_back(kernelTrsf);
    }
}

void Reader3MF::LoadVertices(const XMLElementList& nodes, MeshPointArray& points)
{
    for (const auto* node : nodes) {
        const auto vertexList = findElements(node, "vertex");
        ReadVertices(vertexList, points);
    }
}

void Reader3MF::ReadVertices(const XMLElementList& vertexList, MeshPointArray& points)
{
    points.reserve(vertexList.size());
    for (const auto* vertexNode : vertexList) {
        const auto* xAttr = findAttribute(*vertexNode, "x");
        const auto* yAttr = findAttribute(*vertexNode, "y");
        const auto* zAttr = findAttribute(*vertexNode, "z");
        if (xAttr && yAttr && zAttr) {
            // NOLINTBEGIN
            float x = std::stof(*xAttr);
            float y = std::stof(*yAttr);
            float z = std::stof(*zAttr);
            points.emplace_back(x, y, z);
            // NOLINTEND
        }
    }
}

void Reader3MF::LoadTriangles(const XMLElementList& nodes, MeshFacetArray& facets)
{
    for (const auto* node : nodes) {
        const auto triangleList = findElements(node, "triangle");
        ReadTriangles(triangleList, facets);
    }
}

void Reader3MF::ReadTriangles(const XMLElementList& triangleList, MeshFacetArray& facets)
{
    facets.reserve(triangleList.size());
    for (const auto* triangleNode : triangleList) {
        const auto* v1Attr = findAttribute(*triangleNode, "v1");
        const auto* v2Attr = findAttribute(*triangleNode, "v2");
        const auto* v3Attr = findAttribute(*triangleNode, "v3");
        if (v1Attr && v2Attr && v3Attr) {
            PointIndex v1 = std::stoul(*v1Attr);
            PointIndex v2 = std::stoul(*v2Attr);
            PointIndex v3 = std::stoul(*v3Attr);
            facets.emplace_back(v1, v2, v3);
        }
    }
}
