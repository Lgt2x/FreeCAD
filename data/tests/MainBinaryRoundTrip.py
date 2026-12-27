# SPDX-License-Identifier: LGPL-2.1-or-later

"""Generate MainBinaryRoundTrip.FCStd using FreeCAD main at 8936841b0603."""

import FreeCAD as App
import Mesh

from pathlib import Path
import os


assert App.Version()[-1] == "8936841b0603c5b58cc1fbcd91d598d8ab68f82f"
path = Path(__file__).with_suffix(".FCStd")
settled_path = path.with_suffix(".settled.FCStd")
if path.exists() or settled_path.exists():
    raise FileExistsError("Remove the old generated fixture before regenerating it")
document = App.newDocument("MainBinaryRoundTrip")
try:
    first = document.addObject("Mesh::Feature", "FirstMesh")
    a, b, c, d = (-0.25, 0, 0.5), (2.5, 0, 0.5), (2.5, 3.25, 0.5), (-0.25, 3.25, 0.5)
    first.Mesh = Mesh.Mesh([(a, b, c), (a, c, d)])
    first.addProperty("App::PropertyString", "Marker")
    first.Marker = "Binary round trip: café"

    second = document.addObject("Mesh::Feature", "SecondMesh")
    a, b, c, d = (0, 0, 0), (1, 0, 0), (0, 2, 0), (0, 0, 3)
    second.Mesh = Mesh.Mesh([(a, c, b), (a, b, d), (a, d, c), (b, c, d)])
    second.Placement.Base = App.Vector(10, -4, 2)

    document.recompute()
    document.saveAs(str(path))
    App.closeDocument(document.Name)
    document = App.openDocument(str(path))
    # Settle transient property flags using the same main build.
    document.saveCopy(str(settled_path))
    os.replace(settled_path, path)
finally:
    App.closeDocument(document.Name)
