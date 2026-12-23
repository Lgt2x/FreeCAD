// SPDX-License-Identifier: LGPL-2.1-or-later

/***************************************************************************
 *   Copyright (c) 2011 Jürgen Riegel <juergen.riegel@web.de>              *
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

#include <xercesc/dom/DOMConfiguration.hpp>
#include <xercesc/dom/DOMLSParser.hpp>
#include <xercesc/framework/MemoryManager.hpp>
#include <xercesc/parsers/XercesDOMParser.hpp>
#include <xercesc/util/OutOfMemoryException.hpp>
#include <xercesc/util/SecurityManager.hpp>
#include <xercesc/util/XMLUni.hpp>

#include "Exception.h"
#include "XMLParser.h"
#include "XMLTools.h"

using namespace XERCES_CPP_NAMESPACE;

namespace
{
class NoEntityExpansion: public SecurityManager
{
public:
    NoEntityExpansion()
    {
        SecurityManager::setEntityExpansionLimit(0);
    }
};

SecurityManager* noEntityExpansion()
{
    // Xerces does not take ownership, so this has to outlive every parser.
    static NoEntityExpansion manager;
    return &manager;
}
}  // namespace

void XMLTools::disableEntities(XercesDOMParser& parser)
{
    parser.setDisableDefaultEntityResolution(true);
    parser.setLoadExternalDTD(false);
    parser.setSecurityManager(noEntityExpansion());
}

void XMLTools::disableEntities(DOMLSParser& parser)
{
    DOMConfiguration* config = parser.getDomConfig();
    config->setParameter(XMLUni::fgXercesDisableDefaultEntityResolution, true);
    config->setParameter(XMLUni::fgXercesLoadExternalDTD, false);
    config->setParameter(XMLUni::fgXercesSecurityManager, noEntityExpansion());
}

void XMLTools::initialize()
{
    Base::InitializeXML();
}

std::string XMLTools::toStdString(const XMLCh* const toTranscode)
{
    initialize();
    if (!toTranscode) {
        return {};
    }
    const TranscodeToStr converted(toTranscode, "UTF-8");
    return {reinterpret_cast<const char*>(converted.str()), converted.length()};
}

std::basic_string<XMLCh> XMLTools::toXMLString(const char* const fromTranscode)
{
    if (!fromTranscode) {
        return {};
    }

    initialize();

    const TranscodeFromStr converted(
        reinterpret_cast<const XMLByte*>(fromTranscode),
        XMLString::stringLen(fromTranscode),
        "UTF-8"
    );
    return {converted.str(), converted.length()};
}

/*!
 * \brief Escape special XML characters in a string.
 *
 * Replaces XML special characters (&, <, >, ", ') with their entity equivalents
 * (&amp;, &lt;, &gt;, &quot;, &apos;).
 *
 * \param input The string to escape
 * \return The escaped string safe for use in XML content or attributes
 */
std::string XMLTools::escapeXml(const std::string& input)
{
    return Base::EscapeXML(input);
}

void XMLTools::terminate()
{
    Base::TerminateXML();
}

void* XStrMemoryManager::allocate(XMLSize_t size)
{
    auto ptr = ::operator new(
        static_cast<size_t>(size),
        static_cast<std::align_val_t>(alignof(XMLCh)),
        std::nothrow
    );
    if (ptr == nullptr && size != 0) {
        throw XERCES_CPP_NAMESPACE::OutOfMemoryException();
    }
    return ptr;
}

void XStrMemoryManager::deallocate(void* p)
{
    ::operator delete(p, static_cast<std::align_val_t>(alignof(XMLCh)));
}
