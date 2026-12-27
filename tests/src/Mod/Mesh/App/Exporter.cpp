// SPDX-License-Identifier: LGPL-2.1-or-later

#include <gtest/gtest.h>
#include <Base/FileInfo.h>
#include <Base/Interpreter.h>
#include <App/Document.h>
#include <App/Part.h>
#include <Base/Tools.h>
#include <src/App/InitApplication.h>
#include <Mod/Mesh/App/Exporter.h>
#include <Mod/Mesh/App/FeatureMeshSolid.h>
#include <Mod/Mesh/App/Mesh.h>
#include <Mod/Mesh/App/MeshFeature.h>
#include <Mod/Mesh/App/Core/IO/Reader3MF.h>
#include <Base/ZipArchive.h>
#include <Base/Stream.h>
#include <src/TempDirectory.h>
#include <src/ZipFixture.h>
#include <QXmlStreamReader>
#include <sstream>
#include <zlib.h>

class MeshArchiveExporterTest: public ::testing::Test
{
protected:
    static void SetUpTestSuite()
    {
        tests::initApplication();
    }

    Mesh::MeshObject triangle() const
    {
        MeshCore::MeshKernel kernel;
        kernel.AddFacet(
            MeshCore::MeshGeomFacet(
                Base::Vector3f(0, 0, 0),
                Base::Vector3f(1, 0, 0),
                Base::Vector3f(0, 1, 0)
            )
        );
        return Mesh::MeshObject(kernel);
    }

    tests::TempDirectory directory {"MeshArchiveExporter"};
};

TEST_F(MeshArchiveExporterTest, ThreeMfFileRoundTrip)
{
    const auto path = directory.string() + "/mesh.3mf";
    {
        Mesh::Exporter3MF exporter(path, {});
        ASSERT_TRUE(exporter.addMesh("triangle", triangle()));
    }
    MeshCore::Reader3MF reader(path);
    ASSERT_TRUE(reader.Load());
    const auto ids = reader.GetMeshIds();
    ASSERT_EQ(ids.size(), 1);
    const auto& mesh = reader.GetMesh(ids.front());
    EXPECT_EQ(mesh.CountPoints(), 3);
    EXPECT_EQ(mesh.CountFacets(), 1);
    EXPECT_FLOAT_EQ(mesh.GetBoundBox().MaxX, 1.0F);
    EXPECT_FLOAT_EQ(mesh.GetBoundBox().MaxY, 1.0F);
}

TEST_F(MeshArchiveExporterTest, ThreeMfStreamRoundTrip)
{
    std::ostringstream bytes;
    MeshCore::Writer3MF writer(bytes);
    const auto mesh = triangle();
    ASSERT_TRUE(writer.AddMesh(mesh.getKernel(), Base::Matrix4D(), "triangle"));
    ASSERT_TRUE(writer.Save());

    std::istringstream input(bytes.str());
    MeshCore::Reader3MF reader(input);
    ASSERT_TRUE(reader.Load());
    const auto ids = reader.GetMeshIds();
    ASSERT_EQ(ids.size(), 1);
    EXPECT_EQ(reader.GetMesh(ids.front()).CountFacets(), 1);
}

TEST_F(MeshArchiveExporterTest, MainDocumentRoundTripPreservesEntryBytes)
{
    const std::string source = std::string(DATADIR) + "/tests/MainBinaryRoundTrip.FCStd";
    const auto destination = directory.string() + "/MainBinaryRoundTrip.FCStd";
    auto& app = App::GetApplication();
    const auto verifyDocument = [&](const std::string& path, bool save) {
        auto* document = app.openDocument(path.c_str());
        ASSERT_NE(document, nullptr);
        const std::string name = document->getName();
        Base::ScopeGuard close([&app, name] { app.closeDocument(name.c_str()); });
        const auto meshes = document->getObjectsOfType<Mesh::Feature>();
        ASSERT_EQ(meshes.size(), 2);
        EXPECT_EQ(meshes[0]->Mesh.getValue().countFacets(), 2);
        EXPECT_EQ(meshes[1]->Mesh.getValue().countFacets(), 4);
        const auto bounds = meshes[0]->Mesh.getValue().getBoundBox();
        EXPECT_DOUBLE_EQ(bounds.MinX, -0.25);
        EXPECT_DOUBLE_EQ(bounds.MaxX, 2.5);
        EXPECT_DOUBLE_EQ(bounds.MaxY, 3.25);
        EXPECT_EQ(meshes[1]->Placement.getValue().getPosition(), Base::Vector3d(10, -4, 2));
        if (save) {
            ASSERT_TRUE(document->saveCopy(destination.c_str()));
        }
    };
    verifyDocument(source, true);
    verifyDocument(destination, false);

    // Only the build-version text is normalized. Every other XML byte,
    // including timestamps and property-status bits, must match.
    const auto normalizedXml = [](std::string content) {
        const std::string attribute = " ProgramVersion=\"";
        const auto start = content.find(attribute);
        EXPECT_NE(start, std::string::npos);
        if (start != std::string::npos) {
            const auto value = start + attribute.size();
            const auto end = content.find('"', value);
            EXPECT_NE(end, std::string::npos);
            if (end != std::string::npos) {
                content.replace(value, end - value, "normalized");
            }
        }
        return content;
    };
    Base::ZipArchive original(source);
    Base::ZipArchive saved(destination);
    ASSERT_EQ(saved.entries().size(), original.entries().size());
    int binaries = 0;
    for (const auto& entry : original.entries()) {
        SCOPED_TRACE(entry.name);
        ASSERT_TRUE(saved.hasEntry(entry.name));
        const auto before = original.readEntry(entry.name);
        const auto after = saved.readEntry(entry.name);
        if (entry.name == "Document.xml") {
            EXPECT_EQ(normalizedXml(after), normalizedXml(before));
        }
        else {
            EXPECT_NE(before.find('\0'), std::string::npos);
            EXPECT_EQ(after, before);
            ++binaries;
        }
    }
    EXPECT_EQ(binaries, 2);
}

TEST_F(MeshArchiveExporterTest, ImportsThreeMfCompressionFlagsAndDataDescriptorsDirectly)
{
    std::ostringstream bytes;
    MeshCore::Writer3MF writer(bytes);
    const auto mesh = triangle();
    ASSERT_TRUE(writer.AddMesh(mesh.getKernel(), Base::Matrix4D(), "triangle"));
    ASSERT_TRUE(writer.Save());
    std::istringstream input(bytes.str());
    Base::ZipArchive exported(input);
    std::ostringstream singleEntry;
    {
        Base::ZipArchive archive(singleEntry, Base::ZipArchive::Mode::Create);
        archive.addEntry("3D/3dmodel.model", exported.readEntry("3D/3dmodel.model"));
        archive.close();
    }

    const auto path = directory.string() + "/flags.3mf";
    for (unsigned char flags : {0x02, 0x04, 0x06, 0x08}) {
        SCOPED_TRACE(static_cast<int>(flags));
        const auto data = tests::zipWithFlags(singleEntry.str(), flags, flags == 0x08);
        {
            Base::ofstream output {Base::FileInfo(path), std::ios::binary};
            output.write(data.data(), data.size());
            ASSERT_TRUE(output.good());
        }
        MeshCore::MeshKernel restored;
        MeshCore::MeshInput importer(restored);
        ASSERT_TRUE(importer.LoadAny(path.c_str()));
        EXPECT_EQ(restored.CountPoints(), 3);
        EXPECT_EQ(restored.CountFacets(), 1);
        EXPECT_FLOAT_EQ(restored.GetBoundBox().MaxX, 1.0F);
        EXPECT_FLOAT_EQ(restored.GetBoundBox().MaxY, 1.0F);
    }
}

TEST_F(MeshArchiveExporterTest, CompressedAmfContainsCompleteModel)
{
    const auto path = directory.string() + "/mesh.amf";
    {
        Mesh::ExporterAMF exporter(path, {}, true);
        ASSERT_TRUE(exporter.addMesh("triangle", triangle()));
    }
    Base::ZipArchive archive(path);
    ASSERT_EQ(archive.entries().size(), 1);
    ASSERT_TRUE(archive.hasEntry("mesh.amf"));
    const auto data = archive.readEntry("mesh.amf");
    QXmlStreamReader xml(QByteArray(data.data(), static_cast<int>(data.size())));
    int vertices = 0;
    int triangles = 0;
    while (!xml.atEnd()) {
        xml.readNext();
        if (xml.isStartElement()) {
            vertices += xml.name() == QLatin1String("vertex");
            triangles += xml.name() == QLatin1String("triangle");
        }
    }
    EXPECT_FALSE(xml.hasError());
    EXPECT_EQ(vertices, 3);
    EXPECT_EQ(triangles, 1);
}

TEST_F(MeshArchiveExporterTest, CompressedVrmlAndX3dMatchPlainExports)
{
    const auto mesh = triangle();
    MeshCore::MeshOutput writer(mesh.getKernel());
    for (const auto format : {MeshCore::MeshIO::WRZ, MeshCore::MeshIO::X3DZ}) {
        const auto path = directory.string()
            + (format == MeshCore::MeshIO::WRZ ? "/mesh.wrz" : "/mesh.x3dz");
        std::ostringstream plain;
        if (format == MeshCore::MeshIO::WRZ) {
            ASSERT_TRUE(writer.SaveVRML(plain));
        }
        else {
            ASSERT_TRUE(writer.SaveX3D(plain));
        }
        ASSERT_TRUE(writer.SaveAny(path.c_str(), format));
        Base::ifstream input {Base::FileInfo(path), std::ios::in | std::ios::binary};
        const std::string bytes(std::istreambuf_iterator<char>(input), {});
        const auto expected = plain.str();
        ASSERT_FALSE(expected.empty());
        std::string decoded(expected.size() + 1, '\0');
        z_stream stream {};
        ASSERT_EQ(inflateInit2(&stream, MAX_WBITS + 16), Z_OK);
        stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(bytes.data()));
        stream.avail_in = static_cast<uInt>(bytes.size());
        stream.next_out = reinterpret_cast<Bytef*>(decoded.data());
        stream.avail_out = static_cast<uInt>(decoded.size());
        const auto result = inflate(&stream, Z_FINISH);
        const auto size = stream.total_out;
        const auto remaining = stream.avail_in;
        inflateEnd(&stream);
        ASSERT_EQ(result, Z_STREAM_END);  // Includes validation of the GZIP CRC/size trailer.
        EXPECT_EQ(remaining, 0);
        decoded.resize(size);
        EXPECT_EQ(decoded, expected);
    }
}

class ExporterTest: public ::testing::Test
{
protected:
    static void SetUpTestSuite()
    {
        tests::initApplication();
    }

    void SetUp() override
    {
        document = App::GetApplication().newDocument("MeshExport");
        fileInfo.setFile(Base::FileInfo::getTempFileName() + ".stl");

        const double value = 10.0;
        cube1 = document->addObject<Mesh::Cube>("Cube1");
        cube1->Length.setValue(value);
        cube1->Width.setValue(value);
        cube1->Height.setValue(value);
        cube2 = document->addObject<Mesh::Cube>("Cube2");
        cube2->Length.setValue(value);
        cube2->Width.setValue(value);
        cube2->Height.setValue(value);

        document->recompute();
    }

    void TearDown() override
    {
        App::GetApplication().closeDocument(document->getName());
        fileInfo.deleteFile();
    }

    App::Document* getDocument() const
    {
        return document;
    }

    std::vector<App::DocumentObject*> getObjects() const
    {
        return {cube1, cube2};
    }

    App::DocumentObject* getMesh2() const
    {
        return cube2;
    }

    void setPlacementTo2ndCube(const Base::Placement& plm)
    {
        cube2->Placement.setValue(plm);
    }

    std::string getFileName() const
    {
        return fileInfo.filePath();
    }

private:
    Base::FileInfo fileInfo;
    App::Document* document {};
    Mesh::Cube* cube1 {};
    Mesh::Cube* cube2 {};
};

// NOLINTBEGIN(cppcoreguidelines-*,readability-*)
TEST_F(ExporterTest, TestSingleMesh)
{
    Base::Placement plm;
    plm.setPosition(Base::Vector3d(10, 5, 2));
    setPlacementTo2ndCube(plm);

    // add extra scope because the file will be written when destroying the exporter
    {
        Mesh::MergeExporter exporter(getFileName(), MeshCore::MeshIO::Format::STL);
        exporter.addObject(getMesh2(), 0.1F);
    }

    Mesh::MeshObject kernel;
    EXPECT_TRUE(kernel.load(getFileName().c_str()));
    auto bbox = kernel.getBoundBox();
    EXPECT_DOUBLE_EQ(bbox.MinX, 5.0);
    EXPECT_DOUBLE_EQ(bbox.MaxX, 15.0);
    EXPECT_DOUBLE_EQ(bbox.MinY, 0.0);
    EXPECT_DOUBLE_EQ(bbox.MaxY, 10.0);
    EXPECT_DOUBLE_EQ(bbox.MinZ, -3.0);
    EXPECT_DOUBLE_EQ(bbox.MaxZ, 7.0);
}

// Test for https://github.com/FreeCAD/FreeCAD/pull/11539
TEST_F(ExporterTest, TestMultipleMeshes)
{
    Base::Placement plm;
    plm.setPosition(Base::Vector3d(10, 5, 2));
    setPlacementTo2ndCube(plm);

    // add extra scope because the file will be written when destroying the exporter
    {
        Mesh::MergeExporter exporter(getFileName(), MeshCore::MeshIO::Format::STL);
        for (auto obj : getObjects()) {
            exporter.addObject(obj, 0.1F);
        }
    }

    Mesh::MeshObject kernel;
    EXPECT_TRUE(kernel.load(getFileName().c_str()));
    auto bbox = kernel.getBoundBox();
    EXPECT_DOUBLE_EQ(bbox.MinX, -5.0);
    EXPECT_DOUBLE_EQ(bbox.MaxX, 15.0);
    EXPECT_DOUBLE_EQ(bbox.MinY, -5.0);
    EXPECT_DOUBLE_EQ(bbox.MaxY, 10.0);
    EXPECT_DOUBLE_EQ(bbox.MinZ, -5.0);
    EXPECT_DOUBLE_EQ(bbox.MaxZ, 7.0);
}

TEST_F(ExporterTest, TestMeshesInPart)
{
    Base::Placement plm;
    plm.setPosition(Base::Vector3d(10, 5, 2));
    setPlacementTo2ndCube(plm);

    // add extra scope because the file will be written when destroying the exporter
    {
        auto part = getDocument()->addObject<App::Part>("Part");
        part->placement().setValue(plm);
        part->addObjects(getObjects());
        Mesh::MergeExporter exporter(getFileName(), MeshCore::MeshIO::Format::STL);
        exporter.addObject(part, 0.1F);
    }

    Mesh::MeshObject kernel;
    EXPECT_TRUE(kernel.load(getFileName().c_str()));
    auto bbox = kernel.getBoundBox();
    EXPECT_DOUBLE_EQ(bbox.MinX, 5.0);
    EXPECT_DOUBLE_EQ(bbox.MaxX, 25.0);
    EXPECT_DOUBLE_EQ(bbox.MinY, 0.0);
    EXPECT_DOUBLE_EQ(bbox.MaxY, 15.0);
    EXPECT_DOUBLE_EQ(bbox.MinZ, -3.0);
    EXPECT_DOUBLE_EQ(bbox.MaxZ, 9.0);
}
// NOLINTEND(cppcoreguidelines-*,readability-*)
