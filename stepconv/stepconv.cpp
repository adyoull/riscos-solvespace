//-----------------------------------------------------------------------------
// StepConv: reads a STEP file with OpenCASCADE and writes the solid in a
// plain form that SolveSpace's STEP linker (importstep.cpp) reads:
//   - the exact shape, as rational Bezier patches of degree 3 or less, each
//     trimmed by Bezier curves of degree 3 or less (what SolveSpace's own
//     surfaces are);
//   - what there is to dimension against: corners, straight edges, circles
//     and arcs, flat faces;
//   - a triangle mesh, for when the exact shape can't be used.
//
// Usage: stepconv [-t TOL] [-a ANGLE] [-s] IN.step OUT
// IN can also be a .brp file: an OpenCASCADE shape, as FreeCAD keeps each
// feature's result in its documents (see SolveSpace's importfcstd.cpp).
//   -t  mesh chord tolerance in mm (default: 1/2000 of the size)
//   -a  mesh angle tolerance in degrees (default 12)
//   -s  write a binary STL file instead (for a slicer)
//   -p FILE  write "percent stage" lines to FILE as it goes
//
// Copyright (c) 2026 Andrew Youll
// Released under the MIT licence: see the LICENSE file.
// SPDX-License-Identifier: MIT
// (OpenCASCADE itself is LGPL 2.1 with its exception.)
//-----------------------------------------------------------------------------
#include <cstdarg>
#include <string>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include <BRepAdaptor_Curve.hxx>
#include <BRep_Builder.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepBndLib.hxx>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <BRepBuilderAPI_NurbsConvert.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <OSD_Parallel.hxx>
#if defined(__riscos__)
#include <pthread.h>
#endif
#include <BRepTools.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <BRep_Builder.hxx>
#include <BRep_CurveRepresentation.hxx>
#include <BRep_ListIteratorOfListOfCurveRepresentation.hxx>
#include <BRep_TEdge.hxx>
#include <BRep_Tool.hxx>
#include <Bnd_Box.hxx>
#include <Geom2d_Curve.hxx>
#include <GeomConvert_ApproxCurve.hxx>
#include <GeomConvert_BSplineCurveToBezierCurve.hxx>
#include <GeomConvert_BSplineSurfaceToBezierSurface.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_BezierCurve.hxx>
#include <Geom_BezierSurface.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_RectangularTrimmedSurface.hxx>
#include <Geom_TrimmedCurve.hxx>
#include <Interface_Static.hxx>
#include <Poly_Triangulation.hxx>
#include <BRepTools_Modifier.hxx>
#include <Quantity_Color.hxx>
#include <StepData_StepModel.hxx>
#include <STEPConstruct.hxx>
#include <STEPConstruct_Styles.hxx>
#include <STEPControl_Reader.hxx>
#include <ShapeBuild_ReShape.hxx>
#include <ShapeFix_Edge.hxx>
#include <ShapeCustom_BSplineRestriction.hxx>
#include <StepRepr_RepresentationItem.hxx>
#include <StepVisual_Colour.hxx>
#include <StepVisual_StyledItem.hxx>
#include <TopTools_DataMapOfShapeShape.hxx>
#include <Transfer_TransientProcess.hxx>
#include <XSControl_TransferReader.hxx>
#include <XSControl_WorkSession.hxx>
#include <ShapeCustom.hxx>
#include <ShapeCustom_RestrictionParameters.hxx>
#include <ShapeFix_Shape.hxx>
#include <ShapeUpgrade_ShapeConvertToBezier.hxx>
#include <ShapeUpgrade_ShapeDivideClosed.hxx>
#include <Standard_Failure.hxx>
#include <Standard_Version.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Vertex.hxx>
#include <TopoDS_Wire.hxx>
#include <gp_Circ.hxx>
#include <gp_Pln.hxx>

// How many solids, and how many of them lie on top of another (their boxes
// share most of the larger one). A FreeCAD document exported whole has a
// solid for every step of the part's history, all in the same place: the
// user is told.
static void CountStacked(const TopoDS_Shape &shape, int *solids, int *stackedCount) {
    std::vector<Bnd_Box> boxes;
    std::vector<double> amounts;
    for(TopExp_Explorer ex(shape, TopAbs_SOLID); ex.More(); ex.Next()) {
        Bnd_Box b;
        BRepBndLib::Add(ex.Current(), b);
        if(b.IsVoid()) continue;
        GProp_GProps props;
        // From the triangles already made (the shape is meshed first): the
        // comparison needs only rough amounts, and the exact volumes took
        // 5.8 s for Griff6's 21 solids on a Pi 4.
        BRepGProp::VolumeProperties(ex.Current(), props, Standard_False, Standard_False, Standard_True);
        boxes.push_back(b);
        amounts.push_back(fabs(props.Mass()));
    }
    auto volume = [](double a0, double b0, double c0, double a1, double b1, double c1) {
        return std::max(0.0, a1 - a0)*std::max(0.0, b1 - b0)*std::max(0.0, c1 - c0);
    };
    std::vector<bool> stacked(boxes.size(), false);
    for(size_t i = 0; i < boxes.size(); i++) for(size_t j = i + 1; j < boxes.size(); j++) {
        double a[6], b[6];
        boxes[i].Get(a[0], a[1], a[2], a[3], a[4], a[5]);
        boxes[j].Get(b[0], b[1], b[2], b[3], b[4], b[5]);
        double shared = volume(std::max(a[0], b[0]), std::max(a[1], b[1]), std::max(a[2], b[2]),
                               std::min(a[3], b[3]), std::min(a[4], b[4]), std::min(a[5], b[5]));
        double larger = std::max(volume(a[0], a[1], a[2], a[3], a[4], a[5]),
                                 volume(b[0], b[1], b[2], b[3], b[4], b[5]));
        // (And much the same amount of material: a part inside
        // another, a lining in its casing, isn't this.)
        double less = std::min(amounts[i], amounts[j]), more = std::max(amounts[i], amounts[j]);
        if(larger > 0 && shared > 0.8*larger && less > 0.5*more) stacked[i] = stacked[j] = true;
    }
    int count = 0;
    for(bool st : stacked) if(st) count++;
    *solids = (int)boxes.size();
    *stackedCount = count;
}

// UnixLib's fwrite flushes a file's buffer at every newline (one file SWI
// per line, whatever the buffer size): written a line at a time, Griff6's
// 9 MB of triangles took 18-20 s on a Pi 4. So output is formatted into
// memory (Put) and written in large blocks (Flush): about 1 s.
static struct { FILE *file; std::string text; } outs[2];
static std::string &TextOf(FILE *f) {
    for(auto &o : outs) if(o.file == f) return o.text;
    for(auto &o : outs) if(o.file == NULL) { o.file = f; return o.text; }
    abort();
}
static void Flush(FILE *f) {
    for(auto &o : outs) if(o.file == f) {
        if(!o.text.empty()) fwrite(o.text.data(), 1, o.text.size(), f);
        o.text.clear();
        o.text.shrink_to_fit();
        o.file = NULL;
    }
}
static void Put(FILE *f, const char *format, ...) {
    std::string &text = TextOf(f);
    char small[256];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(small, sizeof small, format, args);
    va_end(args);
    if(n < 0) return;
    if((size_t)n < sizeof small) {
        text.append(small, n);
    } else {
        std::string big(n + 1, 0);
        va_start(args, format);
        vsnprintf(&big[0], n + 1, format, args);
        va_end(args);
        text.append(big.data(), n);
    }
    if(text.size() >= (1u << 20)) {
        fwrite(text.data(), 1, text.size(), f);
        text.clear();
    }
}

static const char *progressFile = NULL;

static void Progress(int percent, const char *stage) {
    if(progressFile == NULL) return;
    FILE *f = fopen(progressFile, "w");
    if(f == NULL) return;
    fprintf(f, "%d %s\n", percent, stage);
    fclose(f);
}

static void Fail(const char *why) {
    fprintf(stderr, "stepconv: %s\n", why);
    Progress(-1, why);
    exit(1);
}

struct Triangle { gp_Pnt a, b, c; int colour; };

//-----------------------------------------------------------------------------
// Colours. A STEP file gives a colour to a solid, or to one face of it
// ("styled items"). OpenCASCADE's reader says which shape each belongs to;
// here that becomes a colour for each face, kept by the face's own identity
// (its TShape), and carried along as the faces are converted. A colour is
// 0xRRGGBB, or -1 for none.
//-----------------------------------------------------------------------------
typedef std::map<const Standard_Transient *, int> ColourMap;

static int ColourOf(const ColourMap &map, const TopoDS_Shape &face) {
    auto it = map.find(face.TShape().get());
    return it == map.end() ? -1 : it->second;
}

static void ReadColours(STEPControl_Reader &reader, ColourMap *map) {
    try {
        STEPConstruct_Styles styles(reader.WS());
        if(!styles.LoadStyles()) return;
        Handle(Transfer_TransientProcess) process =
            reader.WS()->TransferReader()->TransientProcess();
        // Whole solids first, then single faces, so a face's own colour wins.
        for(int pass = 0; pass < 2; pass++) {
            for(int i = 1; i <= styles.NbStyles(); i++) {
                Handle(StepVisual_StyledItem) style = styles.Style(i);
                Handle(StepVisual_Colour) surface, boundary, curve, render;
                Standard_Real transparency = 0;
                Standard_Boolean component = Standard_False;
                if(!styles.GetColors(style, surface, boundary, curve, render, transparency,
                                     component)) {
                    continue;
                }
                Handle(StepVisual_Colour) use = !surface.IsNull() ? surface : render;
                Quantity_Color colour;
                if(use.IsNull() || !STEPConstruct_Styles::DecodeColor(use, colour)) continue;
                if(style->Item().IsNull()) continue;
                TopoDS_Shape shape = STEPConstruct::FindShape(process, style->Item());
                if(shape.IsNull()) continue;
                if((pass == 1) != (shape.ShapeType() == TopAbs_FACE)) continue;
                Standard_Real r, g, b;
                colour.Values(r, g, b, Quantity_TOC_sRGB);
                auto byte = [](double v) { return (int)std::max(0.0, std::min(255.0, v*255 + 0.5)); };
                int rgb = (byte(r) << 16) | (byte(g) << 8) | byte(b);
                for(TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next()) {
                    (*map)[ex.Current().TShape().get()] = rgb;
                }
            }
        }
    } catch(const Standard_Failure &) {
        // A file whose styles can't be followed just has no colours.
    }
}

// Faces are meshed in parallel when there is more than one core to do it
// on (set in main).
static bool parallelMesh = false;

// The mesh, with every triangle's corners anticlockwise seen from outside.
static void MeshOf(const TopoDS_Shape &shape, double chord, double angle,
                   const ColourMap &colours, std::vector<Triangle> *tris)
{
    BRepMesh_IncrementalMesh mesher(shape, chord, Standard_False, angle,
                                    parallelMesh ? Standard_True : Standard_False);
    for(TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next()) {
        TopoDS_Face face = TopoDS::Face(ex.Current());
        TopLoc_Location loc;
        Handle(Poly_Triangulation) tri = BRep_Tool::Triangulation(face, loc);
        if(tri.IsNull()) continue;
        gp_Trsf trsf = loc.Transformation();
        bool reversed = face.Orientation() == TopAbs_REVERSED;
        for(int i = 1; i <= tri->NbTriangles(); i++) {
            int n1, n2, n3;
            tri->Triangle(i).Get(n1, n2, n3);
            if(reversed) std::swap(n2, n3);
            Triangle t;
            t.colour = ColourOf(colours, face);
            t.a = tri->Node(n1).Transformed(trsf);
            t.b = tri->Node(n2).Transformed(trsf);
            t.c = tri->Node(n3).Transformed(trsf);
            tris->push_back(t);
        }
    }
}

static void WriteStl(const char *path, const std::vector<Triangle> &tris) {
    FILE *f = fopen(path, "wb");
    if(f == NULL) Fail("can't write the output file");
    char header[80] = "Binary STL from StepConv (OpenCASCADE)";
    fwrite(header, 1, 80, f);
    unsigned int n = (unsigned int)tris.size();
    unsigned char count[4] = { (unsigned char)n, (unsigned char)(n >> 8),
                               (unsigned char)(n >> 16), (unsigned char)(n >> 24) };
    fwrite(count, 1, 4, f);
    for(const Triangle &t : tris) {
        gp_Vec normal = gp_Vec(t.a, t.b).Crossed(gp_Vec(t.a, t.c));
        if(normal.Magnitude() > 1e-30) normal.Normalize();
        float v[12] = { (float)normal.X(), (float)normal.Y(), (float)normal.Z(),
                        (float)t.a.X(), (float)t.a.Y(), (float)t.a.Z(),
                        (float)t.b.X(), (float)t.b.Y(), (float)t.b.Z(),
                        (float)t.c.X(), (float)t.c.Y(), (float)t.c.Z() };
        unsigned char record[50] = {};
        memcpy(record, v, 48);          // little-endian IEEE floats, as STL wants
        fwrite(record, 1, 50, f);
    }
    if(fclose(f) != 0) Fail("can't write the output file");
}

static void P(FILE *f, const gp_Pnt &p) { Put(f, " %.17g %.17g %.17g", p.X(), p.Y(), p.Z()); }
static void D(FILE *f, const gp_Dir &d) { Put(f, " %.17g %.17g %.17g", d.X(), d.Y(), d.Z()); }

// What there is to dimension against, from the shape as the file has it.
static void WriteReferences(FILE *f, const TopoDS_Shape &shape) {
    TopTools_IndexedMapOfShape vertices, edges, faces;
    TopExp::MapShapes(shape, TopAbs_VERTEX, vertices);
    TopExp::MapShapes(shape, TopAbs_EDGE, edges);
    TopExp::MapShapes(shape, TopAbs_FACE, faces);

    for(int i = 1; i <= vertices.Extent(); i++) {
        Put(f, "P");
        P(f, BRep_Tool::Pnt(TopoDS::Vertex(vertices(i))));
        Put(f, "\n");
    }
    for(int i = 1; i <= edges.Extent(); i++) {
        TopoDS_Edge edge = TopoDS::Edge(edges(i));
        if(BRep_Tool::Degenerated(edge)) continue;
        BRepAdaptor_Curve curve;
        try { curve.Initialize(edge); } catch(const Standard_Failure &) { continue; }
        gp_Pnt a = curve.Value(curve.FirstParameter()), b = curve.Value(curve.LastParameter());
        if(curve.GetType() == GeomAbs_Line) {
            if(a.Distance(b) < 1e-7) continue;
            Put(f, "L"); P(f, a); P(f, b); Put(f, "\n");
        } else if(curve.GetType() == GeomAbs_Circle) {
            gp_Circ circle = curve.Circle();
            double sweep = curve.LastParameter() - curve.FirstParameter();
            bool whole = fabs(sweep - 2*M_PI) < 1e-9;
            // An arc runs anticlockwise about the normal from the first point.
            Put(f, "C"); P(f, circle.Location()); D(f, circle.Axis().Direction());
            Put(f, " %.17g %d", circle.Radius(), whole ? 1 : 0);
            P(f, a); P(f, b); Put(f, "\n");
        }
    }
    for(int i = 1; i <= faces.Extent(); i++) {
        TopoDS_Face face = TopoDS::Face(faces(i));
        BRepAdaptor_Surface surface(face, Standard_True);
        if(surface.GetType() != GeomAbs_Plane) continue;
        gp_Pln plane = surface.Plane();
        gp_Dir normal = plane.Axis().Direction();
        if(face.Orientation() == TopAbs_REVERSED) normal.Reverse();
        gp_Pnt at = surface.Value((surface.FirstUParameter() + surface.LastUParameter())/2,
                                  (surface.FirstVParameter() + surface.LastVParameter())/2);
        Put(f, "F"); P(f, at); D(f, normal); Put(f, "\n");
    }
}

static void ColourCensus(const char *stage, const TopoDS_Shape &shape, const ColourMap &colours) {
    if(getenv("STEPCONV_DEBUG") == NULL) return;
    int with = 0, without = 0, unknown = 0;
    for(TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next()) {
        auto it = colours.find(ex.Current().TShape().get());
        if(it == colours.end()) unknown++; else if(it->second < 0) without++; else with++;
    }
    fprintf(stderr, "%s: faces with a colour %d, with none %d, not in the map %d\n", stage, with,
            without, unknown);
}

static void Census(const char *stage, const TopoDS_Shape &shape) {
    if(getenv("STEPCONV_DEBUG") == NULL) return;
    TopTools_IndexedMapOfShape edges, faces;
    TopExp::MapShapes(shape, TopAbs_EDGE, edges);
    TopExp::MapShapes(shape, TopAbs_FACE, faces);
    std::map<std::string, int> kinds;
    for(int i = 1; i <= edges.Extent(); i++) {
        TopoDS_Edge edge = TopoDS::Edge(edges(i));
        if(BRep_Tool::Degenerated(edge)) { kinds["degenerate"]++; continue; }
        double f, l;
        Handle(Geom_Curve) c = BRep_Tool::Curve(edge, f, l);
        if(c.IsNull()) { kinds["no 3d curve"]++; continue; }
        kinds[std::string("E ") + c->DynamicType()->Name()]++;
    }
    for(int i = 1; i <= faces.Extent(); i++) {
        Handle(Geom_Surface) sf = BRep_Tool::Surface(TopoDS::Face(faces(i)));
        if(sf.IsNull()) { kinds["F with no surface"]++; continue; }
        std::string kind = std::string("F ") + sf->DynamicType()->Name();
        Handle(Geom_BSplineSurface) bs = Handle(Geom_BSplineSurface)::DownCast(sf);
        if(!bs.IsNull()) {
            char detail[120];
            snprintf(detail, sizeof detail, " deg %dx%d poles %dx%d%s%s%s", bs->UDegree(), bs->VDegree(),
                     bs->NbUPoles(), bs->NbVPoles(), bs->IsURational() || bs->IsVRational() ? " rational" : "",
                     bs->IsUPeriodic() ? " u-periodic" : "", bs->IsVPeriodic() ? " v-periodic" : "");
            kind += detail;
        }
        kinds[kind]++;
    }
    fprintf(stderr, "%s: %d faces, %d edges\n", stage, faces.Extent(), edges.Extent());
    for(auto &k : kinds) fprintf(stderr, "    %s x %d\n", k.first.c_str(), k.second);
}

// The exact shape. Returns false (having written nothing that matters) if
// some face or edge didn't come out as a Bezier of degree 3 or less.
// A surface that is of degree 3 or less one way and higher the other, and
// rational only the low way: what FreeCAD makes when it turns a spline
// profile about an axis, or sweeps one along a line. The general degree
// reduction below would refit it both ways, losing the exact arc and making
// some ten times the patches (and at a fine tolerance not finishing at all).
// Here only the high way is refitted: each row of poles is a curve, each is
// fitted with a cubic (weights and all), and the cubics are put on the same
// knots. The error of the surface is about the worst row's. Parameters are kept, so
// the face's curves in the surface still fit.
static Handle(Geom_BSplineSurface) ReduceOneWay(const Handle(Geom_BSplineSurface) &given,
                                                double tol, double size) {
    Handle(Geom_BSplineSurface) sf = Handle(Geom_BSplineSurface)::DownCast(given->Copy());
    bool highV = sf->VDegree() > 3 && sf->UDegree() <= 3;
    bool highU = sf->UDegree() > 3 && sf->VDegree() <= 3;
    if(!highV && !highU) return NULL;
    if(highV && sf->IsVPeriodic()) sf->SetVNotPeriodic();
    if(highU && sf->IsUPeriodic()) sf->SetUNotPeriodic();
    int nu = sf->NbUPoles(), nv = sf->NbVPoles();
    int rows = highV ? nu : nv, along = highV ? nv : nu;
    auto pole   = [&](int r, int k) { return highV ? sf->Pole(r, k) : sf->Pole(k, r); };
    auto weight = [&](int r, int k) { return highV ? sf->Weight(r, k) : sf->Weight(k, r); };
    int nk = highV ? sf->NbVKnots() : sf->NbUKnots();
    TColStd_Array1OfReal knots(1, nk);
    TColStd_Array1OfInteger mults(1, nk);
    if(highV) { sf->VKnots(knots); sf->VMultiplicities(mults); }
    else      { sf->UKnots(knots); sf->UMultiplicities(mults); }
    int degree = highV ? sf->VDegree() : sf->UDegree();

    // Two curves for each row: its poles times their weights, and the
    // weights themselves (as x, times the size of the part, so that the one
    // tolerance suits both). Where the weights of a row are all the same,
    // the second isn't needed.
    std::vector<Handle(Geom_BSplineCurve)> fitted(2*rows);
    std::vector<bool> varies(rows, false);
    std::vector<double> allKnots;
    for(int r = 1; r <= rows; r++) {
        for(int k = 2; k <= along; k++) {
            if(weight(r, k) <= 0) return NULL;
            if(fabs(weight(r, k) - weight(r, 1)) > 1e-12*fabs(weight(r, 1))) varies[r - 1] = true;
        }
        for(int which = 0; which < 2; which++) {
            if(which == 1 && !varies[r - 1]) continue;
            TColgp_Array1OfPnt poles(1, along);
            for(int k = 1; k <= along; k++) {
                double w = weight(r, k);
                poles(k) = which == 0 ? gp_Pnt(pole(r, k).XYZ()*w) : gp_Pnt(w*size, 0, 0);
            }
            Handle(Geom_BSplineCurve) curve = new Geom_BSplineCurve(poles, knots, mults, degree);
            GeomConvert_ApproxCurve fit(curve, tol*0.25, GeomAbs_C1, 2000, 3);
            if(!fit.IsDone() || !fit.HasResult() || fit.MaxError() > tol) return NULL;
            Handle(Geom_BSplineCurve) c = fit.Curve();
            if(c.IsNull() || c->Degree() > 3 || c->IsRational()) return NULL;
            if(c->IsPeriodic()) c->SetNotPeriodic();
            if(c->Degree() < 3) c->IncreaseDegree(3);
            for(int k = 1; k <= c->NbKnots(); k++) allKnots.push_back(c->Knot(k));
            fitted[2*(r - 1) + which] = c;
        }
    }
    // The same knots for all of them: every knot once, the inner ones
    // doubled (cubic and C1).
    std::sort(allKnots.begin(), allKnots.end());
    double span = allKnots.back() - allKnots.front();
    std::vector<double> merged;
    for(double k : allKnots) {
        if(merged.empty() || k - merged.back() > 1e-9*span) merged.push_back(k);
    }
    if(merged.size() < 2) return NULL;
    int np = 0;
    Handle(Geom_BSplineCurve) any;
    for(Handle(Geom_BSplineCurve) &c : fitted) {
        if(c.IsNull()) continue;
        // Its own knots onto the merged ones exactly, so that none is added
        // a hair away from one it has.
        for(int k = 1; k <= c->NbKnots(); k++) {
            double was = c->Knot(k), best = merged[0];
            for(double m : merged) if(fabs(m - was) < fabs(best - was)) best = m;
            if(best != was) c->SetKnot(k, best);
        }
        for(size_t k = 1; k + 1 < merged.size(); k++) {
            c->InsertKnot(merged[k], 2, 0.0, Standard_False);
        }
        if(c->NbKnots() != (int)merged.size()) return NULL;
        if(np == 0) np = c->NbPoles();
        if(c->NbPoles() != np) return NULL;
        any = c;
    }
    TColStd_Array1OfReal newKnots(1, (int)merged.size());
    TColStd_Array1OfInteger newMults(1, (int)merged.size());
    for(int k = 1; k <= (int)merged.size(); k++) {
        newKnots(k) = any->Knot(k);
        newMults(k) = any->Multiplicity(k);
    }
    auto newWeight = [&](int r, int k) {
        return varies[r - 1] ? fitted[2*(r - 1) + 1]->Pole(k).X()/size : weight(r, 1);
    };
    auto newPole = [&](int r, int k) {
        return gp_Pnt(fitted[2*(r - 1)]->Pole(k).XYZ()/newWeight(r, k));
    };
    for(int r = 1; r <= rows; r++) for(int k = 1; k <= np; k++) if(newWeight(r, k) <= 1e-9) return NULL;
    int ok = highV ? sf->NbUKnots() : sf->NbVKnots();
    TColStd_Array1OfReal otherKnots(1, ok);
    TColStd_Array1OfInteger otherMults(1, ok);
    if(highV) { sf->UKnots(otherKnots); sf->UMultiplicities(otherMults); }
    else      { sf->VKnots(otherKnots); sf->VMultiplicities(otherMults); }
    if(highV) {
        TColgp_Array2OfPnt poles(1, rows, 1, np);
        TColStd_Array2OfReal weights(1, rows, 1, np);
        for(int r = 1; r <= rows; r++) for(int k = 1; k <= np; k++) {
            poles(r, k) = newPole(r, k);
            weights(r, k) = newWeight(r, k);
        }
        return new Geom_BSplineSurface(poles, weights, otherKnots, newKnots, otherMults, newMults,
                                       sf->UDegree(), 3, sf->IsUPeriodic(), Standard_False);
    } else {
        TColgp_Array2OfPnt poles(1, np, 1, rows);
        TColStd_Array2OfReal weights(1, np, 1, rows);
        for(int r = 1; r <= rows; r++) for(int k = 1; k <= np; k++) {
            poles(k, r) = newPole(r, k);
            weights(k, r) = newWeight(r, k);
        }
        return new Geom_BSplineSurface(poles, weights, newKnots, otherKnots, newMults, otherMults,
                                       3, sf->VDegree(), Standard_False, sf->IsVPeriodic());
    }
}

static bool WriteExact(FILE *f, const TopoDS_Shape &original, double size,
                       const ColourMap &originalColours, std::string *why) {
    // The colour of each face as it is now; remade after every stage.
    ColourMap colours = originalColours;
    bool coloured = !colours.empty();
    TopoDS_Shape shape = original;
    Census("original", shape);
    ColourCensus("original", shape, colours);
    // How closely the curves and surfaces are refitted: a hundred-thousandth
    // of the part's size, a micron at most. (Ten times finer, and the edges
    // of a part with spline faces come out in thousands of slivers.)
    double tol = std::max(1e-7, std::min(1e-3, size*1e-5));
    if(getenv("STEPCONV_RTOL")) tol = atof(getenv("STEPCONV_RTOL"));

    Progress(30, "surfaces");
    // A closed face (a whole turn of a cylinder, the inside of a groove) in
    // two halves: SolveSpace couldn't always cut such a face's outline into
    // triangles ("couldn't find an ear"), so the part came in as triangles
    // only. In two, it's exact (FreeCAD's PartDesignExample). STEPCONV_
    // SPLITCLOSED=0 leaves them whole.
    {
        int split = getenv("STEPCONV_SPLITCLOSED") ? atoi(getenv("STEPCONV_SPLITCLOSED")) : 1;
        if(split > 0) {
            ShapeUpgrade_ShapeDivideClosed divide(shape);
            divide.SetNbSplitPoints(split);
            if(divide.Perform()) {
                if(coloured) {
                    // A face that was split keeps its colour in both halves.
                    ColourMap next;
                    Handle(ShapeBuild_ReShape) context = divide.GetContext();
                    for(TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next()) {
                        TopoDS_Shape now = context->Apply(ex.Current());
                        int colour = ColourOf(colours, ex.Current());
                        for(TopExp_Explorer f(now, TopAbs_FACE); f.More(); f.Next()) {
                            next[f.Current().TShape().get()] = colour;
                        }
                    }
                    colours = next;
                }
                shape = divide.Result();
            }
            Census("closed faces split", shape);
        }
    }
    // Everything as NURBS, then nothing above degree 3 (rational ones of
    // degree 2, from circles, are left exact). A whole turn comes out as
    // three patches of a third of a turn each, with exact edges between
    // them. (Dividing into quarter turns first, with ShapeDivideAngle, gave
    // approximated seams in dozens of pieces, which SolveSpace's Booleans
    // then failed on.)
    {
        BRepBuilderAPI_NurbsConvert convert(shape, Standard_True);
        if(!convert.IsDone()) { *why = "couldn't convert to NURBS"; return false; }
        // OpenCASCADE 7.9 leaves a face that was a B-spline already with no
        // surface at all (7.6 kept it): give such a face its own surface back.
        for(TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next()) {
            TopoDS_Face was = TopoDS::Face(ex.Current());
            TopoDS_Shape now = convert.ModifiedShape(was);
            if(now.IsNull() || now.ShapeType() != TopAbs_FACE) continue;
            TopLoc_Location loc;
            if(!BRep_Tool::Surface(TopoDS::Face(now), loc).IsNull()) continue;
            Handle(Geom_Surface) surface = BRep_Tool::Surface(was, loc);
            if(surface.IsNull()) continue;
            BRep_Builder builder;
            builder.UpdateFace(TopoDS::Face(now), surface, loc, BRep_Tool::Tolerance(was));
            // And its edges lost their curves in that surface along with it
            // (those whose own curves were converted did): made again.
            {
                int made = 0, edgeCount = 0;
                ShapeFix_Edge fix;
                TopoDS_Face face = TopoDS::Face(now);
                for(TopExp_Explorer ex(face, TopAbs_EDGE); ex.More(); ex.Next()) {
                    TopoDS_Edge edge = TopoDS::Edge(ex.Current());
                    edgeCount++;
                    double first, last;
                    if(!BRep_Tool::CurveOnSurface(edge, face, first, last).IsNull()) continue;
                    if(BRep_Tool::Degenerated(edge)) continue;
                    if(fix.FixAddPCurve(edge, face, Standard_False, 1e-7)) made++;
                    fix.FixSameParameter(edge, face, 0.0);
                }
                if(getenv("STEPCONV_DEBUG")) {
                    fprintf(stderr, "a face without a surface: %d edges, %d curves made again\n", edgeCount, made);
                }
            }
        }
        if(coloured) {
            ColourMap next;
            for(TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next()) {
                TopoDS_Shape now = convert.ModifiedShape(ex.Current());
                if(now.IsNull()) now = ex.Current();
                next[now.TShape().get()] = ColourOf(colours, ex.Current());
            }
            colours = next;
        }
        shape = convert.Shape();
    }
    // Every face on one Bezier patch and, with "curves", every edge one
    // Bezier curve.
    auto toBezier = [&](bool curves) {
        ShapeUpgrade_ShapeConvertToBezier bezier(shape);
        bezier.SetSurfaceConversion(Standard_True);
        bezier.SetBSplineMode(Standard_True);
        bezier.SetPlaneMode(Standard_True);
        bezier.SetRevolutionMode(Standard_True);
        bezier.SetExtrusionMode(Standard_True);
        bezier.Set3dConversion(curves);
        bezier.Set3dLineConversion(curves);
        bezier.Set3dCircleConversion(curves);
        bezier.Set3dConicConversion(curves);
        bezier.Set2dConversion(curves);
        bezier.Perform();
        if(coloured) {
            // A face may have become several, one for each patch.
            ColourMap next;
            Handle(ShapeBuild_ReShape) context = bezier.GetContext();
            for(TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next()) {
                TopoDS_Shape now = context.IsNull() ? ex.Current() : context->Apply(ex.Current());
                if(now.IsNull()) continue;
                int colour = ColourOf(colours, ex.Current());
                for(TopExp_Explorer fx(now, TopAbs_FACE); fx.More(); fx.Next()) {
                    next[fx.Current().TShape().get()] = colour;
                }
            }
            colours = next;
        }
        shape = bezier.Result();
    };
    // Surfaces that are high one way only, that way only (see ReduceOneWay).
    if(getenv("STEPCONV_NO_ONEWAY") == NULL) {
        double fitTol = std::max(tol, std::min(1e-3, size*1e-5));
        if(getenv("STEPCONV_FTOL")) fitTol = atof(getenv("STEPCONV_FTOL"));
        TopTools_IndexedMapOfShape faces;
        TopExp::MapShapes(shape, TopAbs_FACE, faces);
        BRep_Builder builder;
        int reducedFaces = 0;
        for(int i = 1; i <= faces.Extent(); i++) {
            TopoDS_Face face = TopoDS::Face(faces(i));
            TopLoc_Location loc;
            Handle(Geom_BSplineSurface) spline =
                Handle(Geom_BSplineSurface)::DownCast(BRep_Tool::Surface(face, loc));
            if(spline.IsNull()) continue;
            Handle(Geom_BSplineSurface) reduced;
            try { reduced = ReduceOneWay(spline, fitTol, size); } catch(const Standard_Failure &) {}
            if(reduced.IsNull()) continue;
            {
                // Checked against what it replaces before it is used.
                double u1, u2, v1, v2, worst = 0;
                spline->Bounds(u1, u2, v1, v2);
                for(int a = 0; a <= 12; a++) for(int b = 0; b <= 40; b++) {
                    double u = u1 + (u2 - u1)*a/12, v = v1 + (v2 - v1)*b/40;
                    worst = std::max(worst, spline->Value(u, v).Distance(reduced->Value(u, v)));
                }
                if(getenv("STEPCONV_DEBUG")) fprintf(stderr, "one way: face %d out by %g\n", i, worst);
                if(worst > fitTol*2) continue;
            }
            reducedFaces++;
            // An edge's curve in the surface is kept under the surface it
            // is in: each is taken out first, and put back under the new one.
            struct InSurface { TopoDS_Edge edge; Handle(Geom2d_Curve) a, b; double first, last; };
            std::vector<InSurface> inSurface;
            TopTools_IndexedMapOfShape faceEdges;
            TopExp::MapShapes(face, TopAbs_EDGE, faceEdges);
            for(int e = 1; e <= faceEdges.Extent(); e++) {
                InSurface is;
                is.edge = TopoDS::Edge(faceEdges(e).Oriented(TopAbs_FORWARD));
                is.a = BRep_Tool::CurveOnSurface(is.edge, face, is.first, is.last);
                if(is.a.IsNull()) continue;
                if(BRep_Tool::IsClosed(is.edge, face)) {
                    double f2, l2;
                    is.b = BRep_Tool::CurveOnSurface(TopoDS::Edge(is.edge.Reversed()), face, f2, l2);
                }
                inSurface.push_back(is);
            }
            builder.UpdateFace(face, reduced, loc, std::max(BRep_Tool::Tolerance(face), fitTol));
            for(InSurface &is : inSurface) {
                double edgeTol = std::max(BRep_Tool::Tolerance(is.edge), fitTol);
                if(is.b.IsNull()) builder.UpdateEdge(is.edge, is.a, face, edgeTol);
                else              builder.UpdateEdge(is.edge, is.a, is.b, face, edgeTol);
                builder.Range(is.edge, face, is.first, is.last);
            }
            for(TopExp_Explorer ex(face, TopAbs_VERTEX); ex.More(); ex.Next()) {
                builder.UpdateVertex(TopoDS::Vertex(ex.Current()), fitTol);
            }
        }
        Census("one way", shape);
    }
    Progress(45, "surfaces");
    Census("nurbs", shape);
    ColourCensus("nurbs", shape, colours);
    {
        // (ShapeCustom::BSplineRestriction, taken apart so that the modifier
        // can be asked what each face became.)
        Handle(ShapeCustom_BSplineRestriction) restriction = new ShapeCustom_BSplineRestriction();
        restriction->SetTol3d(tol);
        restriction->SetTol2d(tol);
        restriction->SetMaxDegree(3);
        restriction->SetMaxNbSegments(100000);
        restriction->SetContinuity3d(GeomAbs_C1);
        restriction->SetContinuity2d(GeomAbs_C1);
        restriction->SetPriority(Standard_True);
        restriction->SetConvRational(Standard_False);
        restriction->SetRestrictionParameters(new ShapeCustom_RestrictionParameters());
        TopTools_DataMapOfShapeShape context;
        BRepTools_Modifier modifier;
        TopoDS_Shape restricted = ShapeCustom::ApplyModifier(shape, restriction, context, modifier);
        if(coloured) {
            // The modifier rebuilds the shape face for face, in the same
            // order (it can't be asked what each face became: for a shape of
            // several solids it is run once for each, and remembers only
            // the last). If the count differs, the colours are dropped.
            ColourMap next;
            TopExp_Explorer was(shape, TopAbs_FACE), now(restricted, TopAbs_FACE);
            for(; was.More() && now.More(); was.Next(), now.Next()) {
                next[now.Current().TShape().get()] = ColourOf(colours, was.Current());
            }
            if(was.More() || now.More()) next.clear();
            colours = next;
        }
        shape = restricted;
    }
    Progress(60, "patches");
    Census("degree 3", shape);
    ColourCensus("degree 3", shape, colours);
    toBezier(true);
    Progress(75, "writing");
    Census("bezier", shape);
    // SolveSpace works on every patch each time the part is redrawn or cut:
    // past a few thousand, the triangles serve better.
    {
        int patches = 0;
        for(TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next()) patches++;
        if(patches > 6000) { *why = "it comes to more than 6000 patches"; return false; }
    }
    ColourCensus("bezier", shape, colours);

    // (Only the edges of faces: a file can hold loose wires too, a FreeCAD
    // sketch exported along with its solid for one.)
    TopTools_IndexedMapOfShape edges, faces;
    TopExp::MapShapes(shape, TopAbs_FACE, faces);
    for(int i = 1; i <= faces.Extent(); i++) TopExp::MapShapes(faces(i), TopAbs_EDGE, edges);

    // An edge too short for SolveSpace to tell its ends apart (a part can
    // have slivers well under a micron long where surfaces just meet) is
    // taken out: its two corners become one, half way.
    TopTools_IndexedMapOfShape corners;
    for(int i = 1; i <= edges.Extent(); i++) TopExp::MapShapes(edges(i), TopAbs_VERTEX, corners);
    std::vector<int> cornerOf(corners.Extent() + 1);
    for(int i = 0; i <= corners.Extent(); i++) cornerOf[i] = i;
    auto root = [&](int c) { while(cornerOf[c] != c) c = cornerOf[c] = cornerOf[cornerOf[c]]; return c; };
    double tooShort = std::max(1e-6, size*1e-5);
    for(int i = 1; i <= edges.Extent(); i++) {
        TopoDS_Edge edge = TopoDS::Edge(edges(i));
        if(BRep_Tool::Degenerated(edge)) continue;
        TopoDS_Vertex vf, vl;
        TopExp::Vertices(edge, vf, vl);
        if(vf.IsNull() || vl.IsNull() || vf.IsSame(vl)) continue;
        double first, last;
        Handle(Geom_Curve) curve = BRep_Tool::Curve(edge, first, last);
        if(curve.IsNull()) continue;
        double span = 0;
        gp_Pnt start = curve->Value(first);
        for(int k = 1; k <= 4; k++) span = std::max(span, start.Distance(curve->Value(first + (last - first)*k/4)));
        if(span >= tooShort) continue;
        int a = root(corners.FindIndex(vf)), b = root(corners.FindIndex(vl));
        if(a != b) cornerOf[b] = a;
    }
    std::vector<gp_XYZ> cornerSum(corners.Extent() + 1, gp_XYZ(0, 0, 0));
    std::vector<int> cornerCount(corners.Extent() + 1, 0);
    for(int i = 1; i <= corners.Extent(); i++) {
        cornerSum[root(i)] += BRep_Tool::Pnt(TopoDS::Vertex(corners(i))).XYZ();
        cornerCount[root(i)]++;
    }
    auto cornerAt = [&](const TopoDS_Vertex &v) {
        int c = root(corners.FindIndex(v));
        return gp_Pnt(cornerSum[c]/cornerCount[c]);
    };

    // Curves: K id degree, then degree+1 lines of x y z w.
    std::vector<bool> usable(edges.Extent() + 1, false);
    for(int i = 1; i <= edges.Extent(); i++) {
        TopoDS_Edge edge = TopoDS::Edge(edges(i));
        if(BRep_Tool::Degenerated(edge)) continue;
        double first, last;
        TopLoc_Location loc;
        Handle(Geom_Curve) curve = BRep_Tool::Curve(edge, loc, first, last);
        if(curve.IsNull()) { *why = "an edge has no curve"; return false; }
        Handle(Geom_TrimmedCurve) trimmed = Handle(Geom_TrimmedCurve)::DownCast(curve);
        if(!trimmed.IsNull()) curve = trimmed->BasisCurve();
        Handle(Geom_BezierCurve) bezier = Handle(Geom_BezierCurve)::DownCast(curve);
        if(bezier.IsNull()) {
            // A B-spline of one span is a Bezier curve by another name.
            // (OpenCASCADE 7.9 leaves those as they are; 7.6 converted them.)
            Handle(Geom_BSplineCurve) spline = Handle(Geom_BSplineCurve)::DownCast(curve);
            if(!spline.IsNull()) {
                GeomConvert_BSplineCurveToBezierCurve pieces(spline, first, last, 1e-9);
                if(pieces.NbArcs() == 1) bezier = pieces.Arc(1);
            }
            if(bezier.IsNull()) { *why = "an edge isn't a Bezier curve"; return false; }
        } else {
            bezier = Handle(Geom_BezierCurve)::DownCast(bezier->Copy());
            if(fabs(first - bezier->FirstParameter()) > 1e-12 ||
               fabs(last - bezier->LastParameter()) > 1e-12) {
                bezier->Segment(first, last);
            }
        }
        if(bezier->Degree() > 3) { *why = "an edge is above degree 3"; return false; }
        if(!loc.IsIdentity()) bezier->Transform(loc.Transformation());
        // Each end exactly at its corner. The curves that meet at a corner
        // were fitted one by one, and can miss it (and each other) by the
        // corner's tolerance; SolveSpace joins trim curves end to end and
        // needs them to meet.
        {
            TopoDS_Vertex vf, vl;
            TopExp::Vertices(edge, vf, vl);
            if(!vf.IsNull() && !vl.IsNull()) {
                gp_Pnt pf = cornerAt(vf), pl = cornerAt(vl);
                double reach = std::max(1e-3, size*1e-4);
                if(bezier->Pole(1).Distance(pf) < reach) bezier->SetPole(1, pf);
                if(bezier->Pole(bezier->NbPoles()).Distance(pl) < reach) {
                    bezier->SetPole(bezier->NbPoles(), pl);
                }
            }
        }
        // An edge with no length isn't an edge.
        {
            double span = 0;
            for(int k = 2; k <= bezier->NbPoles(); k++) {
                span = std::max(span, bezier->Pole(1).Distance(bezier->Pole(k)));
            }
            if(span < 1e-9) continue;
            TopoDS_Vertex vf, vl;
            TopExp::Vertices(edge, vf, vl);
            if(span < tooShort && !vf.IsNull() && !vl.IsNull() &&
               root(corners.FindIndex(vf)) == root(corners.FindIndex(vl))) continue;
        }
        Put(f, "K %d %d\n", i, bezier->Degree());
        for(int k = 1; k <= bezier->NbPoles(); k++) {
            P(f, bezier->Pole(k));
            Put(f, " %.17g\n", bezier->Weight(k));
        }
        usable[i] = true;
    }

    // Surfaces: S id degm degn colour, then (degm+1)*(degn+1) lines of x y z w
    // (first index outermost), then its trim loops: W n, and n lines of
    // "curve backwards". The patch's normal (du x dv) points out of the
    // solid; each loop runs anticlockwise seen from outside, holes clockwise.
    int notPatches = 0;
    for(int i = 1; i <= faces.Extent(); i++) {
        TopoDS_Face face = TopoDS::Face(faces(i));
        TopLoc_Location loc;
        Handle(Geom_Surface) surface = BRep_Tool::Surface(face, loc);
        Handle(Geom_RectangularTrimmedSurface) trimmed =
            Handle(Geom_RectangularTrimmedSurface)::DownCast(surface);
        if(!trimmed.IsNull()) surface = trimmed->BasisSurface();
        Handle(Geom_BezierSurface) bezier = Handle(Geom_BezierSurface)::DownCast(surface);
        if(bezier.IsNull()) {
            // Likewise a B-spline surface that is all one patch.
            Handle(Geom_BSplineSurface) spline = Handle(Geom_BSplineSurface)::DownCast(surface);
            if(!spline.IsNull() && !spline->IsUPeriodic() && !spline->IsVPeriodic()) {
                GeomConvert_BSplineSurfaceToBezierSurface pieces(spline);
                if(pieces.NbUPatches() == 1 && pieces.NbVPatches() == 1) bezier = pieces.Patch(1, 1);
            }
            if(bezier.IsNull()) {
                if(getenv("STEPCONV_DEBUG")) {
                    double u1, u2, v1, v2;
                    BRepTools::UVBounds(face, u1, u2, v1, v2);
                    fprintf(stderr, "not a patch: %s", surface->DynamicType()->Name());
                    if(!spline.IsNull()) {
                        fprintf(stderr, " deg %dx%d knots %dx%d u %g..%g v %g..%g; face u %g..%g v %g..%g",
                                spline->UDegree(), spline->VDegree(), spline->NbUKnots(), spline->NbVKnots(),
                                spline->UKnot(1), spline->UKnot(spline->NbUKnots()),
                                spline->VKnot(1), spline->VKnot(spline->NbVKnots()), u1, u2, v1, v2);
                    }
                    fprintf(stderr, "\n");
                    notPatches++;
                    continue;
                }
                *why = "a face isn't a Bezier patch"; return false;
            }
        } else {
            bezier = Handle(Geom_BezierSurface)::DownCast(bezier->Copy());
        }
        if(bezier->UDegree() > 3 || bezier->VDegree() > 3) {
            *why = "a face is above degree 3"; return false;
        }
        if(!loc.IsIdentity()) bezier->Transform(loc.Transformation());
        bool reversed = face.Orientation() == TopAbs_REVERSED;
        int nu = bezier->NbUPoles(), nv = bezier->NbVPoles();
        Put(f, "S %d %d %d %d\n", i, nu - 1, nv - 1, coloured ? ColourOf(colours, face) : -1);
        for(int a = 1; a <= nu; a++) {
            for(int b = 1; b <= nv; b++) {
                // A reversed face: run u the other way, which turns the normal over.
                int ua = reversed ? nu + 1 - a : a;
                P(f, bezier->Pole(ua, b));
                Put(f, " %.17g\n", bezier->Weight(ua, b));
            }
        }
        for(TopExp_Explorer wx(face, TopAbs_WIRE); wx.More(); wx.Next()) {
            TopoDS_Wire wire = TopoDS::Wire(wx.Current());
            std::vector<std::pair<int, int>> loop;
            for(BRepTools_WireExplorer ex(wire, face); ex.More(); ex.Next()) {
                TopoDS_Edge edge = ex.Current();
                if(BRep_Tool::Degenerated(edge)) continue;
                int id = edges.FindIndex(edge);
                if(id < 1) { *why = "a face uses an edge that wasn't converted"; return false; }
                if(!usable[id]) continue;       // it had no length
                loop.push_back(std::make_pair(id, edge.Orientation() == TopAbs_REVERSED ? 1 : 0));
            }
            if(getenv("STEPCONV_DEBUG")) {
                int all = 0, degenerate = 0;
                for(TopExp_Explorer ex(wire, TopAbs_EDGE); ex.More(); ex.Next()) {
                    all++;
                    if(BRep_Tool::Degenerated(TopoDS::Edge(ex.Current()))) degenerate++;
                }
                int walked = 0;
                for(BRepTools_WireExplorer ex(wire, face); ex.More(); ex.Next()) walked++;
                if(all != walked) {
                    fprintf(stderr, "face %d (%dx%d): wire of %d edges (%d degenerate), walked %d\n",
                            i, nu - 1, nv - 1, all, degenerate, walked);
                }
            }
            if(loop.empty()) continue;
            Put(f, "W %d\n", (int)loop.size());
            for(auto &e : loop) Put(f, "%d %d\n", e.first, e.second);
        }
        Put(f, "E\n");
    }
    if(notPatches > 0) { *why = "a face isn't a Bezier patch"; return false; }
    return true;
}

static bool EndsWith(const char *s, const char *end) {
    size_t a = strlen(s), b = strlen(end);
    if(a < b) return false;
    for(size_t i = 0; i < b; i++) {
        if(tolower((unsigned char)s[a - b + i]) != end[i]) return false;
    }
    return true;
}

int main(int argc, char **argv) {
    double chord = 0, angle = 12;
    bool stl = false;
    int at = 1;
    while(at < argc && argv[at][0] == '-' && argv[at][1] != 0) {
        if(strcmp(argv[at], "-t") == 0 && at + 1 < argc) { chord = atof(argv[at + 1]); at += 2; }
        else if(strcmp(argv[at], "-a") == 0 && at + 1 < argc) { angle = atof(argv[at + 1]); at += 2; }
        else if(strcmp(argv[at], "-p") == 0 && at + 1 < argc) { progressFile = argv[at + 1]; at += 2; }
        else if(strcmp(argv[at], "-s") == 0) { stl = true; at++; }
        else break;
    }
    if(argc - at != 2) {
        fprintf(stderr, "Usage: stepconv [-t TOL] [-a ANGLE] [-s] [-p PROGRESS] IN.step OUT\n"
                        "OpenCASCADE " OCC_VERSION_COMPLETE "\n");
        return 2;
    }
    const char *in = argv[at], *out = argv[at + 1];

#if defined(__riscos__)
    // MWC: OpenCASCADE's meshing threads may run on the worker cores. UnixLib
    // ignores the request when MWC isn't loaded, and then reports one core,
    // so the meshing stays on this thread as before. SolveSpace$MWC set to 0
    // keeps everything on core 0. This must come before OpenCASCADE first
    // counts the cores (it remembers the count).
    {
        const char *mwc = getenv("SolveSpace$MWC");
        if(!(mwc && mwc[0] == '0')) pthread_mwc_default_np(1);
    }
#endif
    parallelMesh = OSD_Parallel::NbLogicalProcessors() > 1;

    try {
        Progress(1, "reading");
        Interface_Static::SetCVal("xstep.cascade.unit", "MM");
        STEPControl_Reader reader;
        TopoDS_Shape shape;
        // (On RISC OS it's named x/brp.)
        bool brep = EndsWith(in, ".brp") || EndsWith(in, "/brp");
        if(brep) {
            BRep_Builder builder;
            if(!BRepTools::Read(shape, in, builder)) Fail("this isn't a shape file (.brp) that can be read");
        } else {
            if(reader.ReadFile(in) != IFSelect_RetDone) Fail("this isn't a STEP file that can be read");
            Progress(10, "reading");
            Interface_Static::SetCVal("xstep.cascade.unit", "MM");
            reader.TransferRoots();
            shape = reader.OneShape();
        }
        if(shape.IsNull()) Fail("the STEP file holds no shape");
        {
            TopExp_Explorer faces(shape, TopAbs_FACE);
            if(!faces.More()) Fail("the STEP file holds no surfaces");
        }
        Progress(20, "meshing");

        Bnd_Box box;
        BRepBndLib::Add(shape, box);
        double x0, y0, z0, x1, y1, z1;
        box.Get(x0, y0, z0, x1, y1, z1);
        double size = sqrt((x1-x0)*(x1-x0) + (y1-y0)*(y1-y0) + (z1-z0)*(z1-z0));
        if(chord <= 0) chord = std::max(size/2000, 1e-4);

        ColourMap colours;
        if(!brep) ReadColours(reader, &colours);

        std::vector<Triangle> tris;
        MeshOf(shape, chord, angle*M_PI/180, colours, &tris);
        if(tris.empty()) Fail("the shape couldn't be turned into triangles");

        // (Said in the last line of the status too, "100 done 21 21", for
        // CuraSlice, which gets only triangles.)
        int solids = 0, stackedSolids = 0;
        CountStacked(shape, &solids, &stackedSolids);
        char done[60];
        snprintf(done, sizeof done, "done %d %d", solids, stackedSolids);

        if(stl) {
            WriteStl(out, tris);
            Progress(100, done);
            return 0;
        }

        FILE *f = fopen(out, "w");
        if(f == NULL) Fail("can't write the output file");
        Put(f, "SSTEP 2\n");
        Put(f, "B %.17g %.17g %.17g %.17g %.17g %.17g\n", x0, y0, z0, x1, y1, z1);
        Put(f, "T %d %d\n", solids, stackedSolids);
        WriteReferences(f, shape);

        // The exact shape goes to a file of its own first, so that a failure
        // half way leaves nothing of it in the output.
        std::string why;
        std::string exactPath = std::string(out) + "-x";
        FILE *fx = fopen(exactPath.c_str(), "w+");
        if(fx == NULL) Fail("can't write the output file");
        bool exact = false;
        if(stackedSolids >= 2) {
            // Exact surfaces of solids that lie inside one another are no
            // use to anyone, and for a part with twenty steps of history
            // they take minutes on a Pi: the triangles will do.
            why = "it holds solids on top of one another";
        } else {
            try {
                exact = WriteExact(fx, shape, size, colours, &why);
            } catch(const Standard_Failure &e) {
                why = e.GetMessageString();
            }
        }
        if(exact) {
            Put(f, "X 1\n");
            Flush(f);
            Flush(fx);
            rewind(fx);
            char buffer[65536];
            size_t n;
            while((n = fread(buffer, 1, sizeof(buffer), fx)) > 0) fwrite(buffer, 1, n, f);
        } else {
            Put(f, "X 0 %s\n", why.c_str());
        }
        Flush(fx);
        fclose(fx);
        remove(exactPath.c_str());

        Progress(90, "writing");
        Put(f, "M %u\n", (unsigned)tris.size());
        for(const Triangle &t : tris) {
            P(f, t.a); P(f, t.b); P(f, t.c); Put(f, " %d\n", t.colour);
        }
        Put(f, "END\n");
        Flush(f);
        if(fclose(f) != 0) Fail("can't write the output file");
        Progress(100, done);
    } catch(const Standard_Failure &e) {
        Fail(e.GetMessageString());
    } catch(const std::exception &e) {
        Fail(e.what());
    }
    return 0;
}
