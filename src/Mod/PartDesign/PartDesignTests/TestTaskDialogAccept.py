# SPDX-License-Identifier: LGPL-2.1-or-later
# SPDX-FileNotice: Part of the FreeCAD project.

"""GUI tests for accepting the PartDesign feature task dialogs."""

import unittest

import FreeCAD
import FreeCADGui
from PySide import QtGui, QtWidgets


class RecomputeObserver:
    """Records the names of the objects that get recomputed."""

    def __init__(self):
        self.names = []

    def slotRecomputedObject(self, obj):
        self.names.append(obj.Name)


class TestTaskDialogAccept(unittest.TestCase):
    """Pressing OK must only settle the edited feature, not the whole document."""

    def setUp(self):
        self.doc = FreeCAD.newDocument("TestTaskDialogAccept")
        self.doc.UndoMode = 1
        self.edited = self.makePad("Edited")
        self.unrelated = self.makePad("Unrelated")
        self.doc.recompute()
        self.assertHeight(self.edited, 15)
        self.assertHeight(self.unrelated, 15)

    def tearDown(self):
        if FreeCADGui.Control.activeDialog():
            self.pressCancel()
        FreeCAD.closeDocument(self.doc.Name)

    def makePad(self, name):
        """Create a body with a 5 mm high box and a 10 mm pad on top of it."""
        body = self.doc.addObject("PartDesign::Body", name + "Body")
        box = body.newObject("PartDesign::AdditiveBox", name + "Box")
        box.Length = 30
        box.Width = 30
        box.Height = 5
        self.doc.recompute()
        pad = body.newObject("PartDesign::Pad", name + "Pad")
        pad.Profile = (box, ["Face6"])
        pad.Length = 10
        return pad

    def assertHeight(self, feature, height):
        self.assertAlmostEqual(feature.Shape.BoundBox.ZLength, height, places=5)

    def processEvents(self):
        for _ in range(5):
            QtWidgets.QApplication.processEvents()

    def openDialog(self, feature):
        FreeCADGui.getDocument(self.doc.Name).setEdit(feature.Name)
        self.processEvents()
        self.assertTrue(FreeCADGui.Control.activeDialog())

    def enterLength(self, length):
        """Change the length in the open dialog, which also recomputes the feature."""
        spinbox = FreeCADGui.getMainWindow().findChild(QtWidgets.QAbstractSpinBox, "lengthEdit")
        self.assertIsNotNone(spinbox)
        spinbox.setProperty("rawValue", length)
        self.processEvents()

    def pressOk(self):
        FreeCADGui.Control.activeTaskDialog().accept()
        self.processEvents()

    def pressCancel(self):
        FreeCADGui.Control.activeTaskDialog().reject()
        self.processEvents()

    def testAcceptRecomputesPendingChange(self):
        """A pending change of an unrelated feature is applied (instead of being discarded)."""
        self.unrelated.Length = 50
        self.openDialog(self.edited)
        self.pressOk()
        self.assertFalse(FreeCADGui.Control.activeDialog())
        self.assertHeight(self.unrelated, 55)
        self.assertNotIn("Touched", self.unrelated.State)

    def testRefusedAcceptKeepsPendingChange(self):
        """A refused OK leaves pending changes of other features pending."""
        self.edited.Type = "UpToFace"  # invalid: there is no face
        self.doc.recompute()
        self.assertIn("Invalid", self.edited.State)
        self.unrelated.Length = 50
        self.openDialog(self.edited)
        self.pressOk()
        self.assertTrue(FreeCADGui.Control.activeDialog())
        self.assertIn("Touched", self.edited.State)
        self.assertIn("Touched", self.unrelated.State)
        self.pressCancel()
        self.doc.recompute()
        self.assertHeight(self.unrelated, 55)

    def testAcceptDoesNotRecomputeEditedFeatureAgain(self):
        """The dialog already computed the feature, so OK does not repeat it."""
        self.openDialog(self.edited)
        self.enterLength(20)
        self.assertHeight(self.edited, 25)
        observer = RecomputeObserver()
        FreeCAD.addDocumentObserver(observer)
        try:
            self.pressOk()
        finally:
            FreeCAD.removeDocumentObserver(observer)
        self.assertFalse(FreeCADGui.Control.activeDialog())
        self.assertIn("EditedBody", observer.names)
        self.assertNotIn(self.edited.Name, observer.names)
        self.assertAlmostEqual(self.edited.Length.Value, 20)
        self.assertHeight(self.edited, 25)


class TestDressUpUndo(unittest.TestCase):
    """Dress-up reference lists must follow document undo and redo."""

    def setUp(self):
        self.doc = FreeCAD.newDocument("TestDressUpUndo")
        self.addCleanup(FreeCAD.closeDocument, self.doc.Name)
        self.doc.UndoMode = 1
        body = self.doc.addObject("PartDesign::Body", "Body")
        self.box = body.newObject("PartDesign::AdditiveBox", "Box")
        self.box.Length = self.box.Width = self.box.Height = 10
        self.doc.recompute()
        self.fillet = body.newObject("PartDesign::Fillet", "Fillet")
        self.fillet.Base = (self.box, ["Edge1"])
        self.fillet.Radius = 1
        self.doc.recompute()
        FreeCADGui.getDocument(self.doc.Name).setEdit(self.fillet.Name)
        self.addCleanup(self.closeDialog)
        QtWidgets.QApplication.processEvents()
        self.references = FreeCADGui.getMainWindow().findChild(
            QtWidgets.QListWidget, "listWidgetReferences"
        )
        self.assertIsNotNone(self.references)

    def closeDialog(self):
        if FreeCADGui.Control.activeDialog():
            FreeCADGui.Control.activeTaskDialog().reject()

    def assertReferences(self, expected):
        self.assertEqual(
            [self.references.item(i).text() for i in range(self.references.count())],
            expected,
        )
        self.assertEqual(list(self.fillet.Base[1]), expected)

    def testUndoRedoReferences(self):
        self.assertReferences(["Edge1"])
        select = FreeCADGui.getMainWindow().findChild(QtWidgets.QToolButton, "buttonRefSel")
        self.assertIsNotNone(select)
        select.setChecked(True)
        self.doc.openTransaction("Add fillet edge")
        FreeCADGui.Selection.addSelection(self.doc.Name, self.box.Name, "Edge2")
        self.assertReferences(["Edge1", "Edge2"])
        self.doc.commitTransaction()
        self.doc.undo()
        QtWidgets.QApplication.processEvents()
        self.assertReferences(["Edge1"])
        self.doc.redo()
        QtWidgets.QApplication.processEvents()
        self.assertReferences(["Edge1", "Edge2"])
        self.doc.undo()
        QtWidgets.QApplication.processEvents()
        self.assertReferences(["Edge1"])

        # A stale entry must not be used as an index into the current references.
        self.references.addItem("Edge2")
        self.references.setCurrentRow(1)
        for action in self.references.actions():
            if (
                action.shortcut().matches(QtGui.QKeySequence(QtGui.QKeySequence.Delete))
                == QtGui.QKeySequence.ExactMatch
            ):
                action.trigger()
                break
        else:
            self.fail("Reference removal action not found")
        self.assertReferences(["Edge1"])
