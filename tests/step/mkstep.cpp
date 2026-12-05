// Host-only: makes test STEP files with OpenCASCADE.
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepFilletAPI_MakeFillet.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCone.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakeSphere.hxx>
#include <BRepPrimAPI_MakeTorus.hxx>
#include <STEPControl_Writer.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <gp_Ax2.hxx>
#include <string>
static void Save(const TopoDS_Shape &s, const std::string &name) {
    STEPControl_Writer w; w.Transfer(s, STEPControl_AsIs); w.Write(name.c_str());
}
int main() {
    TopoDS_Shape box = BRepPrimAPI_MakeBox(60, 40, 20).Shape();
    Save(box, "box.step");
    TopoDS_Shape hole = BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(30, 20, -5), gp_Dir(0, 0, 1)), 8, 30).Shape();
    TopoDS_Shape plate = BRepAlgoAPI_Cut(box, hole).Shape();
    Save(plate, "plate.step");
    Save(BRepPrimAPI_MakeCylinder(10, 30).Shape(), "cylinder.step");
    Save(BRepPrimAPI_MakeSphere(15).Shape(), "sphere.step");
    Save(BRepPrimAPI_MakeTorus(20, 5).Shape(), "torus.step");
    Save(BRepPrimAPI_MakeCone(10, 4, 20).Shape(), "cone.step");
    Save(BRepPrimAPI_MakeCone(10, 0, 20).Shape(), "conetip.step");
    BRepFilletAPI_MakeFillet fillet(plate);
    for(TopExp_Explorer ex(plate, TopAbs_EDGE); ex.More(); ex.Next()) fillet.Add(2.0, TopoDS::Edge(ex.Current()));
    Save(fillet.Shape(), "filleted.step");
    TopoDS_Shape boss = BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(15, 20, 20), gp_Dir(0, 0, 1)), 6, 12).Shape();
    Save(BRepAlgoAPI_Fuse(plate, boss).Shape(), "bracket.step");
    return 0;
}
