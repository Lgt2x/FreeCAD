# SPDX-License-Identifier: LGPL-2.1-or-later
# SPDX-FileNotice: Part of the FreeCAD project.

import math

import FreeCAD
import FreeCADGui
import Part
from PySide import QtCore

from SketcherTests.GuiTestCase import SketcherGuiTestCase


class TestPolylineGui(SketcherGuiTestCase):
    def test_start_arc_on_existing_line(self):
        self.check_initial_segment((10, 10), (20, 20), Part.ArcOfCircle)

    def test_start_clockwise_arc_on_existing_line(self):
        self.check_initial_segment((10, 10), (20, 0), Part.ArcOfCircle)

    def test_start_arc_on_line_start(self):
        self.check_initial_segment((-30, 10), (-40, 20), Part.ArcOfCircle)

    def test_free_start_remains_line(self):
        self.check_initial_segment((0, -10), (10, -20), Part.LineSegment)

    def test_start_arc_on_existing_arc(self):
        geometry = Part.ArcOfCircle(
            Part.Circle(FreeCAD.Vector(-10, 10, 0), FreeCAD.Vector(0, 0, 1), 20),
            0,
            math.pi / 2,
        )
        self.check_initial_segment((10, 10), (20, 0), Part.ArcOfCircle, geometry)

    def check_initial_segment(self, start, end, expected_type, geometry=None):
        FreeCADGui.activateWorkbench("SketcherWorkbench")
        self.doc = FreeCAD.newDocument("PolylineArc")
        sketch = self.doc.addObject("Sketcher::SketchObject", "Sketch")
        if geometry is None:
            geometry = Part.LineSegment(FreeCAD.Vector(-30, 10, 0), FreeCAD.Vector(10, 10, 0))
        sketch.addGeometry(geometry)
        self.doc.recompute()
        FreeCADGui.activeDocument().setEdit(sketch.Name)
        self.flush_gui(300)
        view = FreeCADGui.activeDocument().activeView()
        view.viewTop()
        view.fitAll()
        self.flush_gui(200)
        viewport = view.graphicsView().viewport()

        def screen(x, y):
            return self.viewport_to_qpoint(
                view, viewport, view.getPointOnViewport(FreeCAD.Vector(x, y, 0))
            )

        FreeCADGui.runCommand("Sketcher_CreatePolyline")
        self.flush_gui(200)
        self.move(viewport, screen(*start))
        self.click(viewport, screen(*start))
        self.move(viewport, screen(*end))
        self.key_click(viewport, QtCore.Qt.Key_M, "m")
        self.click(viewport, screen(*end))
        self.assertEqual(sketch.GeometryCount, 2)
        self.assertIsInstance(sketch.Geometry[1], expected_type)
        self.assertEqual(sketch.solve(), 0)
        if expected_type is Part.ArcOfCircle:
            arc = sketch.Geometry[1]
            point = FreeCAD.Vector(*start, 0)
            self.assertLess(
                min((arc.StartPoint - point).Length, (arc.EndPoint - point).Length), 1e-6
            )
            self.assertTrue(
                any(c.Type in ("Tangent", "Perpendicular") for c in sketch.Constraints)
            )
        self.key_click(viewport, QtCore.Qt.Key_R, "r")
        self.assertEqual(sketch.GeometryCount, 1)
        self.assertIsInstance(sketch.Geometry[0], type(geometry))
        self.move(viewport, screen(*end))
        self.click(viewport, screen(*end))
        self.assertEqual(sketch.GeometryCount, 2)
        self.assertIsInstance(sketch.Geometry[1], expected_type)
        self.assertEqual(sketch.solve(), 0)
