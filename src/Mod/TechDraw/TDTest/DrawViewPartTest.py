# SPDX-License-Identifier: LGPL-2.1-or-later

# basic test script for TechDraw module
# creates a page and 1 view


import FreeCAD
import unittest
from .TechDrawTestUtilities import createPageWithSVGTemplate
from PySide import QtCore

class DrawViewPartTest(unittest.TestCase):
    def setUp(self):
        """Creates a page and a view"""
        FreeCAD.newDocument("TDPart")
        FreeCAD.setActiveDocument("TDPart")
        FreeCAD.ActiveDocument = FreeCAD.getDocument("TDPart")

        FreeCAD.ActiveDocument.addObject("Part::Box", "Box")

        self.page = createPageWithSVGTemplate()
        self.page.Scale = 5.0
        # page.ViewObject.show()    # unit tests run in console mode
        print("DrawViewPart test: page created")

        self.view = FreeCAD.ActiveDocument.addObject("TechDraw::DrawViewPart", "View")
        self.page.addView(self.view)
        self.view.Source = [FreeCAD.ActiveDocument.Box]
        FreeCAD.ActiveDocument.recompute()

        #wait for threads to complete before checking result
        loop = QtCore.QEventLoop()

        timer = QtCore.QTimer()
        timer.setSingleShot(True)
        timer.timeout.connect(loop.quit)

        timer.start(2000)   #2 second delay
        loop.exec_()

    def tearDown(self):
        print("DrawViewPart test finished")
        FreeCAD.closeDocument("TDPart")

    def testMakeDrawViewPart(self):
        """Tests if a view can be added to page"""
        print("testing DrawViewPart")
        view = self.view
        edges = view.getVisibleEdges()
        self.assertEqual(len(edges), 4, "DrawViewPart has wrong number of edges")
        self.assertTrue("Up-to-date" in view.State, "DrawViewPart is not Up-to-date")

    def testDecorateCosmeticLine(self):
        """Decorates a cosmetic edge and checks its format."""
        view = self.view
        edgeName = f"Edge{len(view.getVisibleEdges())}"
        tag = view.makeCosmeticLine(FreeCAD.Vector(0, 0, 0), FreeCAD.Vector(10, 10, 0))
        self.assertEqual(view.getCosmeticEdgeBySelection(edgeName).Tag, tag)

        lineNumber = 8
        weight = 0.75
        color = (0.25, 0.5, 0.75, 0.5)
        visible = False
        view.decorateLine(edgeName, lineNumber, weight, color, visible)
        lineFormat = view.getCosmeticEdgeBySelection(edgeName).Format
        self.assertEqual(lineFormat["lineNumber"], lineNumber)
        self.assertEqual(lineFormat["style"], 0)
        self.assertAlmostEqual(lineFormat["weight"], weight)
        self.assertEqual(lineFormat["color"], color)
        self.assertEqual(lineFormat["visible"], visible)
        self.assertEqual(len(view.GeomFormats), 0)

    def checkUndoRestores(self, make, remove, items):
        doc = FreeCAD.ActiveDocument
        doc.UndoMode = 1
        doc.openTransaction("Add")
        tag = make()
        doc.commitTransaction()
        doc.openTransaction("Remove")
        remove(tag)
        doc.commitTransaction()
        self.assertEqual(len(items()), 0)

        doc.undo()
        self.assertEqual([item.Tag for item in items()], [tag])

        doc.redo()
        self.assertEqual(len(items()), 0)

    def testUndoRemoveCosmeticEdge(self):
        view = self.view
        self.checkUndoRestores(
            lambda: view.makeCosmeticLine(FreeCAD.Vector(0, 0, 0), FreeCAD.Vector(10, 10, 0)),
            view.removeCosmeticEdge,
            lambda: view.CosmeticEdges,
        )

    def testUndoRemoveCosmeticVertex(self):
        view = self.view
        self.checkUndoRestores(
            lambda: view.makeCosmeticVertex(FreeCAD.Vector(1, 1, 0)),
            view.removeCosmeticVertex,
            lambda: view.CosmeticVertexes,
        )

    def testUndoRemoveCenterLine(self):
        view = self.view
        self.checkUndoRestores(
            lambda: view.makeCenterLine(["Face0"], 0),
            view.removeCenterLine,
            lambda: view.CenterLines,
        )


class CenterMarkTest(unittest.TestCase):
    """Exercise center marks in the page scene and rendered output (issue #31738)."""

    def setUp(self):
        import FreeCADGui
        import Part
        from PySide import QtWidgets

        self.preferences = FreeCAD.ParamGet(
            "User parameter:BaseApp/Preferences/Mod/TechDraw/Decorations"
        )
        saved = {entry[1]: entry[2] for entry in self.preferences.GetContents()}

        def restorePreferences():
            for key in ("ShowCenterMarks", "PrintCenterMarks"):
                if key in saved:
                    self.preferences.SetBool(key, saved[key])
                else:
                    self.preferences.RemBool(key)

        self.addCleanup(restorePreferences)
        framePreferences = FreeCAD.ParamGet(
            "User parameter:BaseApp/Preferences/Mod/TechDraw/View"
        )
        frameSettings = {entry[1]: entry[2] for entry in framePreferences.GetContents()}
        if "ViewFrameMode" in frameSettings:
            self.addCleanup(
                framePreferences.SetInt, "ViewFrameMode", frameSettings["ViewFrameMode"]
            )
        else:
            self.addCleanup(framePreferences.RemInt, "ViewFrameMode")
        # ViewFrameMode::AlwaysOff (QGIView.h); selection still shows the frame.
        framePreferences.SetInt("ViewFrameMode", 2)
        self.preferences.SetBool("ShowCenterMarks", True)
        self.preferences.SetBool("PrintCenterMarks", False)
        self.doc = FreeCAD.newDocument("CenterMarks")
        self.addCleanup(FreeCAD.closeDocument, self.doc.Name)
        source = self.doc.addObject("Part::Feature", "Circle")
        source.Shape = Part.Wire([Part.makeCircle(10)])
        self.page = createPageWithSVGTemplate(self.doc)
        self.view = self.doc.addObject("TechDraw::DrawViewPart", "View")
        self.page.addView(self.view)
        self.view.Source = [source]
        self.view.Direction = (0, 0, 1)
        self.doc.recompute()
        FreeCADGui.activeDocument().getObject(self.page.Name).show()
        loop = QtCore.QEventLoop()
        QtCore.QTimer.singleShot(2000, loop.quit)
        loop.exec_()
        FreeCADGui.updateGui()
        # QGIUserTypes.h: QGICMark = QGraphicsItem::UserType + 14.
        marks = [
            item
            for widget in FreeCADGui.getMainWindow().findChildren(QtWidgets.QGraphicsView)
            for item in widget.scene().items()
            if item.type() == 65536 + 14
        ]
        self.assertEqual(len(marks), 1)
        self.scene = marks[0].scene()

    def centerMark(self):
        import FreeCADGui

        FreeCADGui.updateGui()
        return next(item for item in self.scene.items() if item.type() == 65536 + 14)

    def testScreenVisibilityWithoutFrame(self):
        """A printable mark remains visible when its view is not selected."""
        import FreeCADGui

        self.assertTrue(self.view.ViewObject.ArcCenterMarks)
        for printMarks in (False, True):
            self.preferences.SetBool("PrintCenterMarks", printMarks)
            for arcMarks in (False, True):
                self.view.ViewObject.ArcCenterMarks = arcMarks
                self.assertEqual(self.centerMark().isVisible(), arcMarks)
                FreeCADGui.Selection.addSelection(self.view)
                self.assertEqual(self.centerMark().isVisible(), arcMarks)
                FreeCADGui.Selection.removeSelection(self.view)
                self.assertEqual(self.centerMark().isVisible(), arcMarks)

    def testShowPreferenceIsOnlyANewViewDefault(self):
        self.assertTrue(self.view.ViewObject.ArcCenterMarks)
        self.preferences.SetBool("ShowCenterMarks", False)
        other = self.doc.addObject("TechDraw::DrawViewPart", "OtherView")
        self.assertFalse(other.ViewObject.ArcCenterMarks)
        self.assertTrue(self.view.ViewObject.ArcCenterMarks)
        self.assertTrue(self.centerMark().isVisible())

    def testExportHonoursPrintPreference(self):
        import tempfile
        import xml.etree.ElementTree as ET
        import TechDrawGui

        def pathCount(filename):
            TechDrawGui.exportPageAsSvg(self.page, filename)
            return len(ET.parse(filename).findall(".//{http://www.w3.org/2000/svg}path"))

        with tempfile.TemporaryDirectory() as directory:
            filename = directory + "/centermarks.svg"
            self.view.ViewObject.ArcCenterMarks = False
            baseline = pathCount(filename)
            for arcMarks in (False, True):
                for printMarks in (False, True):
                    with self.subTest(arcMarks=arcMarks, printMarks=printMarks):
                        self.view.ViewObject.ArcCenterMarks = arcMarks
                        self.preferences.SetBool("PrintCenterMarks", printMarks)
                        count = pathCount(filename)
                        if arcMarks and printMarks:
                            self.assertGreater(count, baseline)
                        else:
                            self.assertEqual(count, baseline)


if __name__ == "__main__":
    unittest.main()
