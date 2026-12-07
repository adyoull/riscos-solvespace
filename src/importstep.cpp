//-----------------------------------------------------------------------------
// Linking a STEP file. STEP isn't read here: a separate program, StepConv
// (built on OpenCASCADE), reads it and writes the solid in a plain form,
// which this file turns into a shell of SolveSpace's own surfaces: rational
// Bezier patches trimmed by Bezier curves. With them come the things there
// are to dimension against: corners, straight edges, circles and arcs, and
// flat faces. If the exact surfaces don't make a closed solid here, the
// converter's triangle mesh is used instead.
//
// A STEP file holds a finished shape, not how it was made, so what is linked
// can be added to and cut into, but its own features can't be changed.
//
// Copyright (c) 2026 Andrew Youll
// Released under the GNU General Public License, version 3 or later.
//-----------------------------------------------------------------------------
#include "solvespace.h"
#include "sketch.h"
#include <cstring>
#include <map>
#include <sstream>
#include <tuple>
#include <sys/stat.h>
#include <vector>

namespace SolveSpace {

namespace Platform {
// On RISC OS the converter is run by the Wimp layer (guiriscos.cpp).
bool RunStepConverter(const std::string &in, const std::string &out, std::string *error);
bool RunStepConverterWith(const std::vector<std::string> &args, std::string *status,
                          std::string *error);
std::string StepCacheDirectory();
}

// The handles of what we make: as importmesh.cpp does it, all in one
// made-up group, since they're copied into the linking group anyway.
static const uint32_t STEP_GROUP = 471;
static const int MAX_POINTS  = 4000;
static const int MAX_LINES   = 4000;
static const int MAX_CIRCLES = 1500;
static const int MAX_FACES   = 1500;

class StepEntities {
public:
    EntityList *el;
    uint32_t    next = 1;

    hEntity Add(Entity *en) {
        en->group.v = STEP_GROUP;
        en->h.v = next++ + STEP_GROUP*65536;
        en->actVisible = true;
        el->Add(en);
        return en->h;
    }
    hEntity Point(Vector p) {
        Entity en = {};
        en.type = Entity::Type::POINT_N_COPY;
        en.actPoint = p;
        en.style.v = Style::DATUM;
        return Add(&en);
    }
    hEntity Normal(Quaternion q, hEntity at) {
        Entity en = {};
        en.type = Entity::Type::NORMAL_N_COPY;
        en.actNormal = q;
        en.point[0] = at;
        en.style.v = Style::NORMALS;
        return Add(&en);
    }
    hEntity Distance(double d) {
        Entity en = {};
        en.type = Entity::Type::DISTANCE_N_COPY;
        en.actDistance = d;
        return Add(&en);
    }
};

struct StepPlane {
    Vector  n;
    double  d;
    hEntity face;
};

// Points are shared: a corner is one point however many edges meet there.
class StepPoints {
public:
    StepEntities        *se;
    std::vector<Vector>  where;
    std::vector<hEntity> which;
    double               eps;

    hEntity At(Vector p) {
        for(size_t i = 0; i < where.size(); i++) {
            if(where[i].Equals(p, eps)) return which[i];
        }
        hEntity h = se->Point(p);
        where.push_back(p);
        which.push_back(h);
        return h;
    }
};

static bool NextLine(std::istringstream &f, std::string *line) {
    while(std::getline(f, *line)) {
        if(!line->empty()) return true;
    }
    return false;
}

// Whether a mesh is a closed solid: no edge left with a triangle on one
// side only.
static bool MeshIsClosed(SMesh *m, int *naked) {
    SKdNode *root = SKdNode::From(m);
    SEdgeList edges = {};
    bool inters = false, leaks = false;
    root->MakeCertainEdgesInto(&edges, EdgeKind::NAKED_OR_SELF_INTER,
                               /*coplanarIsInter=*/true, &inters, &leaks);
    if(naked != NULL) *naked = edges.l.n;
    edges.Clear();
    return !leaks;
}

// How many triangle edges have no partner running the other way, once
// corners closer than eps are taken to be the same corner.
static int OpenEdges(SMesh *m, double eps) {
    std::map<std::tuple<long long, long long, long long>, int> ids;
    auto idOf = [&](Vector p) {
        auto key = std::make_tuple((long long)llround(p.x/eps), (long long)llround(p.y/eps),
                                   (long long)llround(p.z/eps));
        auto it = ids.find(key);
        if(it != ids.end()) return it->second;
        int id = (int)ids.size();
        ids[key] = id;
        return id;
    };
    std::map<std::pair<int, int>, int> edges;
    for(STriangle &tr : m->l) {
        int v[3] = { idOf(tr.a), idOf(tr.b), idOf(tr.c) };
        for(int i = 0; i < 3; i++) {
            int a = v[i], b = v[(i + 1) % 3];
            if(a == b) continue;
            edges[std::make_pair(a, b)]++;
        }
    }
    int open = 0;
    for(auto &e : edges) {
        auto twin = edges.find(std::make_pair(e.first.second, e.first.first));
        int have = twin == edges.end() ? 0 : twin->second;
        if(e.second > have) open += e.second - have;
    }
    return open;
}

struct StepResult {
    bool        exactGiven  = false;    // the converter wrote exact surfaces
    bool        exactUsed   = false;    // and they made a closed solid here
    std::string whyNot;
    int         surfaces = 0, curves = 0, triangles = 0, naked = 0;
    int         points = 0, lines = 0, circles = 0, faces = 0;
    double      size = 0;
    double      shellVolume = 0, meshVolume = 0;
    // What was found the last time this converted file was read: 1 the
    // exact surfaces were good, 0 they weren't, -1 not known yet.
    int         knownVerdict = -1;
    // How many solids the file holds, and how many lie on top of another.
    int         solids = 0, stacked = 0;
    // Where to leave the converter's mesh when the exact shell is used.
    SMesh      *keepMesh = NULL;
};

// The converter's mesh of each linked STEP file whose exact surfaces are in
// use, by file name.
static std::map<std::string, SMesh> converterMeshes;

SMesh *StepConverterMesh(const Platform::Path &filename) {
    auto it = converterMeshes.find(filename.raw);
    if(it == converterMeshes.end() || it->second.IsEmpty()) return NULL;
    return &it->second;
}

static bool ReadConverted(const std::string &data, EntityList *el, SMesh *m, SShell *sh,
                          StepResult *res)
{
    std::istringstream f(data);
    std::string line;
    if(!NextLine(f, &line) || line.compare(0, 5, "SSTEP") != 0) return false;

    // The chord tolerance while the part is read (its curves are made into
    // chords here, once, and the check below triangulates all of it): put
    // back on the way out.
    struct ChordTol {
        double saved = SS.chordTolCalculated;
        ~ChordTol() { SS.chordTolCalculated = saved; }
    } chordTol;

    StepEntities se = {};
    se.el = el;

    Vector lo = {}, hi = {};
    std::vector<StepPlane> planes;
    StepPoints points;
    points.se = &se;
    points.eps = 1e-6;

    // The origin and axes of the file, as for an STL: something to put the
    // part in place with even if it has no flat face or straight edge.
    hEntity origin = se.Point({});
    points.where.push_back({});
    points.which.push_back(origin);
    se.Normal(Quaternion::From({1, 0, 0}, {0, 1, 0}), origin);
    se.Normal(Quaternion::From({0, 1, 0}, {0, 0, 1}), origin);
    se.Normal(Quaternion::From({0, 0, 1}, {1, 0, 0}), origin);

    RgbaColor color = RgbaColor::From(90, 120, 140);
    std::map<int, hSCurve> curveOf;
    std::vector<int> timesUsed;
    bool exactBroken = false;

    while(NextLine(f, &line)) {
        std::istringstream ls(line);
        std::string what;
        ls >> what;
        if(what == "B") {
            ls >> lo.x >> lo.y >> lo.z >> hi.x >> hi.y >> hi.z;
            res->size = hi.Minus(lo).Magnitude();
            points.eps = std::max(1e-6, res->size*1e-9);
            // A thousandth of the part's size, or the sketch's own if that
            // is coarser. (A new sketch has nothing to go by, and its
            // tolerance is next to nothing: a part of a thousand patches
            // then took minutes to check.)
            SS.chordTolCalculated = std::max(chordTol.saved, std::max(1e-4, res->size*0.001));
        } else if(what == "T") {
            ls >> res->solids >> res->stacked;
        } else if(what == "P") {
            Vector p;
            ls >> p.x >> p.y >> p.z;
            if(res->points < MAX_POINTS) {
                points.At(p);
                res->points++;
            }
        } else if(what == "L") {
            Vector a, b;
            ls >> a.x >> a.y >> a.z >> b.x >> b.y >> b.z;
            if(res->lines < MAX_LINES) {
                Entity en = {};
                en.type = Entity::Type::LINE_SEGMENT;
                en.point[0] = points.At(a);
                en.point[1] = points.At(b);
                en.construction = true;
                en.style.v = Style::CONSTRUCTION;
                se.Add(&en);
                res->lines++;
            }
        } else if(what == "C") {
            Vector c, n, a, b;
            double r;
            int whole;
            ls >> c.x >> c.y >> c.z >> n.x >> n.y >> n.z >> r >> whole
               >> a.x >> a.y >> a.z >> b.x >> b.y >> b.z;
            // (Not one whose centre is well outside the part, a shallow arc
            // of large radius: its centre point would be part of the sketch,
            // and Zoom To Fit then shows the part small in the middle of
            // nothing. Its ends are corners, and are there anyway.)
            double away = res->size*0.25;
            bool outside = res->size > 0 &&
                (c.x < lo.x - away || c.y < lo.y - away || c.z < lo.z - away ||
                 c.x > hi.x + away || c.y > hi.y + away || c.z > hi.z + away);
            if(res->circles < MAX_CIRCLES && r > 0 && !outside) {
                Vector u = n.Normal(0), v = n.Normal(1);
                hEntity centre = points.At(c);
                Entity en = {};
                en.point[0] = centre;
                en.normal = se.Normal(Quaternion::From(u, v), centre);
                en.construction = true;
                en.style.v = Style::CONSTRUCTION;
                if(whole) {
                    en.type = Entity::Type::CIRCLE;
                    en.distance = se.Distance(r);
                } else {
                    en.type = Entity::Type::ARC_OF_CIRCLE;
                    en.point[1] = points.At(a);
                    en.point[2] = points.At(b);
                }
                se.Add(&en);
                res->circles++;
            }
        } else if(what == "F") {
            Vector p, n;
            ls >> p.x >> p.y >> p.z >> n.x >> n.y >> n.z;
            n = n.WithMagnitude(1);
            double d = n.Dot(p);
            bool have = false;
            for(StepPlane &sp : planes) {
                if(sp.n.Equals(n, 1e-9) && fabs(sp.d - d) < points.eps*10) { have = true; break; }
            }
            if(!have && res->faces < MAX_FACES) {
                Entity en = {};
                en.type = Entity::Type::FACE_NORMAL_PT;
                en.actPoint = p;
                en.actNormal = Quaternion::From(0, n.x, n.y, n.z);
                StepPlane sp = { n, d, se.Add(&en) };
                planes.push_back(sp);
                res->faces++;
            }
        } else if(what == "X") {
            int given = 0;
            ls >> given;
            res->exactGiven = given != 0;
            if(!res->exactGiven) {
                std::getline(ls, res->whyNot);
                while(!res->whyNot.empty() && res->whyNot[0] == ' ') res->whyNot.erase(0, 1);
            }
        } else if(what == "K") {
            int id, deg;
            ls >> id >> deg;
            if(deg < 1 || deg > 3) return false;
            SCurve sc = {};
            sc.isExact = true;
            sc.exact.deg = deg;
            for(int i = 0; i <= deg; i++) {
                if(!NextLine(f, &line)) return false;
                std::istringstream ps(line);
                ps >> sc.exact.ctrl[i].x >> sc.exact.ctrl[i].y >> sc.exact.ctrl[i].z
                   >> sc.exact.weight[i];
            }
            // A straight edge written as a curve of higher degree becomes a
            // line: as a curve it would get points along its length, which
            // the triangulation of a flat or ruled surface leaves out, and
            // the surface on the other side of the edge would not.
            if(deg > 1) {
                Vector a = sc.exact.ctrl[0], b = sc.exact.ctrl[deg];
                double len = b.Minus(a).Magnitude();
                bool straight = len > 0;
                for(int i = 1; i < deg && straight; i++) {
                    double t = sc.exact.ctrl[i].Minus(a).Dot(b.Minus(a))/(len*len);
                    Vector on = a.Plus(b.Minus(a).ScaledBy(t));
                    if(sc.exact.ctrl[i].Minus(on).Magnitude() > 1e-9*(1 + len) ||
                       t < -1e-9 || t > 1 + 1e-9) {
                        straight = false;
                    }
                }
                if(straight) sc.exact = SBezier::From(a, b);
            }
            // No piece of the curve turns through more than about twelve
            // degrees, however coarse the chord tolerance is: a part from
            // another program can have a sliver of a face between two arcs
            // (the edge of a chamfer on a cylinder, say), and with coarse
            // chords its two sides would cross.
            double turn = 0;
            for(int i = 1; i < sc.exact.deg; i++) {
                Vector u = sc.exact.ctrl[i].Minus(sc.exact.ctrl[i - 1]),
                       v = sc.exact.ctrl[i + 1].Minus(sc.exact.ctrl[i]);
                if(u.Magnitude() > 1e-12 && v.Magnitude() > 1e-12) {
                    double c = u.Dot(v)/(u.Magnitude()*v.Magnitude());
                    turn += acos(std::max(-1.0, std::min(1.0, c)));
                }
            }
            double maxDt = turn > 1e-6 ? std::min(1.0, (12*PI/180)/turn) : 0.0;
            (sc.exact).MakePwlInto(&(sc.pts), 0, maxDt);
            curveOf[id] = sh->curve.AddAndAssignId(&sc);
            res->curves++;
        } else if(what == "S") {
            int id, degm, degn, rgb = -1;
            ls >> id >> degm >> degn;
            if(!(ls >> rgb)) rgb = -1;
            if(degm < 1 || degm > 3 || degn < 1 || degn > 3) return false;
            SSurface ss = {};
            ss.degm = degm;
            ss.degn = degn;
            // The colour the file gives the face, or ours if it gives none.
            ss.color = rgb < 0 ? color
                               : RgbaColor::From((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
            for(int i = 0; i <= degm; i++) {
                for(int j = 0; j <= degn; j++) {
                    if(!NextLine(f, &line)) return false;
                    std::istringstream ps(line);
                    ps >> ss.ctrl[i][j].x >> ss.ctrl[i][j].y >> ss.ctrl[i][j].z
                       >> ss.weight[i][j];
                }
            }
            // A flat patch takes the face entity of the plane it lies in.
            if(degm == 1 && degn == 1) {
                Vector n = ss.NormalAt(0.5, 0.5).WithMagnitude(1);
                double d = n.Dot(ss.PointAt(0.5, 0.5));
                for(StepPlane &sp : planes) {
                    if(sp.n.Equals(n, 1e-6) && fabs(sp.d - d) < std::max(1e-6, res->size*1e-7)) {
                        ss.face = sp.face.v;
                        break;
                    }
                }
            }
            hSSurface hs = sh->surface.AddAndAssignId(&ss);
            res->surfaces++;

            // Its trims, until the E line.
            while(NextLine(f, &line)) {
                if(line == "E") break;
                std::istringstream ws(line);
                std::string w;
                int n = 0;
                ws >> w >> n;
                if(w != "W") return false;
                for(int i = 0; i < n; i++) {
                    if(!NextLine(f, &line)) return false;
                    std::istringstream ts(line);
                    int curve = 0, backwards = 0;
                    ts >> curve >> backwards;
                    auto it = curveOf.find(curve);
                    if(it == curveOf.end()) return false;
                    hSCurve hc = it->second;
                    SCurve *sc = sh->curve.FindById(hc);
                    // A curve lies between two surfaces. One that a third
                    // surface uses, or that the same surface uses twice,
                    // isn't something our shells can hold.
                    if(sc->surfA.v == 0) {
                        sc->surfA = hs;
                    } else if(sc->surfB.v == 0 && sc->surfA.v != hs.v) {
                        sc->surfB = hs;
                    } else {
                        exactBroken = true;
                    }
                    // The file's loops run anticlockwise seen from outside
                    // the solid; SolveSpace's run the other way.
                    STrimBy stb = STrimBy::EntireCurve(sh, hc, backwards == 0);
                    sh->surface.FindById(hs)->trim.Add(&stb);
                }
            }
        } else if(what == "M") {
            int n = 0;
            ls >> n;
            for(int i = 0; i < n; i++) {
                if(!NextLine(f, &line)) return false;
                std::istringstream ts(line);
                STriangle tr = {};
                int rgb = -1;
                ts >> tr.a.x >> tr.a.y >> tr.a.z >> tr.b.x >> tr.b.y >> tr.b.z
                   >> tr.c.x >> tr.c.y >> tr.c.z;
                if(!(ts >> rgb)) rgb = -1;
                Vector n3 = tr.Normal();
                if(n3.Magnitude() < 1e-20) continue;
                n3 = n3.WithMagnitude(1);
                tr.an = tr.bn = tr.cn = n3;
                tr.meta.color = rgb < 0 ? color
                    : RgbaColor::From((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
                double d = n3.Dot(tr.a);
                for(StepPlane &sp : planes) {
                    if(sp.n.Equals(n3, 1e-6) && fabs(sp.d - d) < std::max(1e-6, res->size*1e-7)) {
                        tr.meta.face = sp.face.v;
                        break;
                    }
                }
                m->AddTriangle(&tr);
            }
            res->triangles = m->l.n;
        } else if(what == "END") {
            break;
        }
    }
    if(m->l.n == 0) return false;

    // Every curve must lie between two surfaces, or the shell isn't closed.
    if(res->exactGiven && !exactBroken) {
        for(SCurve &sc : sh->curve) {
            if(sc.surfA.v == 0 || sc.surfB.v == 0) { exactBroken = true; break; }
        }
    }
    if(res->exactGiven && exactBroken) res->whyNot = "its surfaces don't join up in pairs";

    // And the test that matters: do our surfaces triangulate into a closed
    // solid? If so the exact shell is what the group gets, and the mesh is
    // made from it as for any other group.
    if(res->exactGiven && !exactBroken && !sh->surface.IsEmpty() && res->knownVerdict >= 0) {
        // Checked before, for this very file: the check below takes most of
        // the time of a link (it triangulates the whole part and looks at
        // every edge), so it is done once.
        res->exactUsed = res->knownVerdict == 1;
        if(!res->exactUsed) res->whyNot = "its surfaces don't make a closed solid here";
    } else if(res->exactGiven && !exactBroken && !sh->surface.IsEmpty()) {
        if(getenv("SOLVESPACE_STEPDEBUG")) {
            int bad = 0;
            for(SSurface &ss : sh->surface) {
                SMesh one = {};
                ss.TriangulateInto(sh, &one);
                if(one.l.n == 0) {
                    bad++;
                    double wmin = 1e9, wmax = -1e9;
                    for(int i = 0; i <= ss.degm; i++) for(int j = 0; j <= ss.degn; j++) {
                        wmin = std::min(wmin, ss.weight[i][j]); wmax = std::max(wmax, ss.weight[i][j]);
                    }
                    if(bad <= 12) fprintf(stderr, "  no triangles: srf %d deg %dx%d trims %d weights %.3g..%.3g size %.3g\n",
                        (int)ss.h.v, ss.degm, ss.degn, ss.trim.n, wmin, wmax,
                        ss.ctrl[0][0].Minus(ss.ctrl[ss.degm][ss.degn]).Magnitude());
                }
                one.Clear();
            }
            fprintf(stderr, "  %d of %d surfaces gave no triangles\n", bad, sh->surface.n);
            int odd = 0;
            for(SSurface &ss : sh->surface) {
                SMesh one = {};
                ss.TriangulateInto(sh, &one);
                SEdgeList trims = {};
                ss.MakeEdgesInto(sh, &trims, SSurface::MakeAs::XYZ);
                int open = OpenEdges(&one, 1e-9);
                if(open != trims.l.n) {
                    odd++;
                    SEdgeList uv = {};
                    ss.MakeEdgesInto(sh, &uv, SSurface::MakeAs::UV);
                    double umin = 1e9, umax = -1e9, vmin = 1e9, vmax = -1e9, off = 0;
                    for(int k = 0; k < uv.l.n; k++) {
                        umin = std::min(umin, uv.l[k].a.x); umax = std::max(umax, uv.l[k].a.x);
                        vmin = std::min(vmin, uv.l[k].a.y); vmax = std::max(vmax, uv.l[k].a.y);
                        off = std::max(off, ss.PointAt(uv.l[k].a.x, uv.l[k].a.y).Minus(trims.l[k].a).Magnitude());
                    }
                    double wmin = 1e9, wmax = -1e9;
                    for(int i = 0; i <= ss.degm; i++) for(int j = 0; j <= ss.degn; j++) {
                        wmin = std::min(wmin, ss.weight[i][j]); wmax = std::max(wmax, ss.weight[i][j]);
                    }
                    if(odd <= 10) fprintf(stderr, "  odd: srf %d deg %dx%d w %.3g..%.3g trims %d (%d edges), mesh %d tris with %d open; u %.4f..%.4f v %.4f..%.4f, curves off surface by up to %.3g\n",
                        (int)ss.h.v, ss.degm, ss.degn, wmin, wmax, ss.trim.n, trims.l.n, one.l.n, open, umin, umax, vmin, vmax, off);
                    uv.Clear();
                }
                trims.Clear();
                one.Clear();
            }
            fprintf(stderr, "  %d surfaces whose mesh edge isn't their trim\n", odd);
        }
        SMesh check = {};
        sh->TriangulateInto(&check);
        if(getenv("SOLVESPACE_STEPDEBUG")) {
            for(double eps : { 1e-7, 1e-6, 1e-5, 1e-4, 1e-3, 1e-2 }) {
                fprintf(stderr, "  open edges at %g: %d\n", eps, OpenEdges(&check, eps));
            }
        }
        bool closed = check.l.n > 0 && MeshIsClosed(&check, &res->naked);
        // And is it the same solid? The converter's mesh says how much
        // there should be of it.
        res->shellVolume = fabs(check.CalculateVolume());
        res->meshVolume  = fabs(m->CalculateVolume());
        bool sameVolume = fabs(res->shellVolume - res->meshVolume) <=
                          0.02*std::max(res->shellVolume, res->meshVolume);
        check.Clear();
        if(closed && sameVolume) {
            res->exactUsed = true;
        } else if(!closed) {
            res->whyNot = "its surfaces don't make a closed solid here";
        } else {
            res->whyNot = "its surfaces don't enclose the right volume here";
        }
    }
    if(res->exactUsed) {
        // (The converter's triangles are kept aside even so: a Boolean that
        // SolveSpace can't do on the exact surfaces is done on these.)
        if(res->keepMesh != NULL) {
            res->keepMesh->Clear();
            res->keepMesh->MakeFromCopyOf(m);
        }
        m->Clear();
    } else {
        sh->Clear();
    }
    return true;
}

// Where the converted form of a STEP file is kept: named after the file,
// its size and its date, so a changed file is converted again.
static Platform::Path ConvertedPath(const Platform::Path &filename) {
    struct stat st = {};
    stat(filename.raw.c_str(), &st);
    uint32_t hash = 2166136261u;
    for(char c : filename.raw) hash = (hash ^ (unsigned char)c)*16777619u;
    hash = (hash ^ (uint32_t)st.st_size)*16777619u;
    hash = (hash ^ (uint32_t)st.st_mtime)*16777619u;
    return Platform::Path::From(Platform::StepCacheDirectory())
        .Join(ssprintf("%08x.sstep", (unsigned)hash));
}

static bool Convert(const Platform::Path &filename, std::string *data, bool *ranConverter) {
    Platform::Path converted = ConvertedPath(filename);
    *ranConverter = false;
    // ("SSTEP 2": with colours. A file kept from before them is made again.)
    if(ReadFile(converted, data) && data->compare(0, 7, "SSTEP 2") == 0 &&
       data->find("\nEND") != std::string::npos) {
        return true;
    }
    *ranConverter = true;
    std::string error;
    if(!Platform::RunStepConverter(filename.raw, converted.raw, &error)) {
        Error(_("Couldn't read the STEP file '%s': %s"), filename.raw.c_str(), error.c_str());
        return false;
    }
    if(!ReadFile(converted, data)) {
        Error(_("Couldn't read the STEP file '%s': the converter wrote nothing."),
              filename.raw.c_str());
        return false;
    }
    return true;
}

bool LinkStep(const Platform::Path &filename, EntityList *el, SMesh *m, SShell *sh) {
    dbp("\nLink STEP file.");
    el->Clear();

    std::string data;
    bool ranConverter = false;
    if(!Convert(filename, &data, &ranConverter)) return false;

    StepResult res;
    // The verdict on the exact surfaces is kept beside the converted file.
    Platform::Path verdictPath = Platform::Path::From(ConvertedPath(filename).raw + "v");
    std::string verdict;
    if(!ranConverter && ReadFile(verdictPath, &verdict) && !verdict.empty()) {
        if(verdict[0] == '1') res.knownVerdict = 1;
        if(verdict[0] == '0') res.knownVerdict = 0;
    }
    bool verdictKnown = res.knownVerdict >= 0;
    auto kept = converterMeshes.find(filename.raw);
    if(kept != converterMeshes.end()) {
        kept->second.Clear();
        converterMeshes.erase(kept);
    }
    SMesh keep = {};
    res.keepMesh = &keep;
    if(!ReadConverted(data, el, m, sh, &res)) {
        el->Clear();
        m->Clear();
        sh->Clear();
        Error(_("Couldn't use the STEP file '%s'."), filename.raw.c_str());
        return false;
    }
    dbp("STEP: %d surfaces, %d curves, exact %d (%s), %d triangles", res.surfaces,
        res.curves, (int)res.exactUsed, res.whyNot.c_str(), res.triangles);
    if(!verdictKnown) WriteFile(verdictPath, res.exactUsed ? "1\n" : "0\n");
    if(res.exactUsed && !keep.IsEmpty()) converterMeshes[filename.raw] = keep;
    else keep.Clear();
    // Said once, when the file is first converted, not at every reload.
    if(ranConverter && !res.exactUsed && res.stacked < 2) {
        Message(_("'%s' has been linked as a triangle mesh, not as exact surfaces "
                  "(%s). It can still be placed, measured, added to and cut, but "
                  "curved faces are made of flat pieces."),
                filename.FileName().c_str(),
                res.whyNot.empty() ? "they couldn't be converted" : res.whyNot.c_str());
    }
    if(ranConverter && res.stacked >= 2) {
        Message(_("'%s' holds %d solids, and %d of them lie on top of one another, so "
                  "some hide the others.\n\n"
                  "FreeCAD writes a file like this when a whole document is exported: "
                  "one solid for every step of the part's history (pad, pockets, "
                  "fillets...), not only the finished part. In FreeCAD, select just "
                  "the finished part in the tree (the last feature, the one that is "
                  "shown) and export again.\n\n"
                  "This one has been linked as it is, as a triangle mesh."),
                filename.FileName().c_str(), res.solids, res.stacked);
    }
    return true;
}

// Does a shell triangulate into a closed solid? (Asked after a Boolean on a
// linked part: see Group::GenerateShellAndMesh.)
bool StepShellIsClosed(SShell *shell) {
    if(shell->surface.IsEmpty()) return true;
    SMesh m = {};
    shell->TriangulateInto(&m);
    bool closed = m.l.n > 0 && MeshIsClosed(&m, NULL);
    m.Clear();
    return closed;
}

bool StepMeshIsClosed(SMesh *mesh) {
    int naked = 0;
    bool closed = MeshIsClosed(mesh, &naked);
    if(getenv("SOLVESPACE_STEPDEBUG")) {
        fprintf(stderr, "  mesh: %d triangles, naked or crossing %d, open edges at 1e-6 %d, at 1e-4 %d, at 1e-2 %d\n",
                mesh->l.n, naked, OpenEdges(mesh, 1e-6), OpenEdges(mesh, 1e-4), OpenEdges(mesh, 1e-2));
    }
    // (Test aid: SOLVESPACE_MESHDUMP=file writes the mesh checked last as a
    // binary STL.)
    if(const char *dump = closed ? NULL : getenv("SOLVESPACE_MESHDUMP")) {
        if(FILE *f = fopen(dump, "wb")) {
            char hdr[80] = {};
            fwrite(hdr, 1, 80, f);
            uint32_t n = mesh->l.n;
            fwrite(&n, 4, 1, f);
            for(const STriangle &t : mesh->l) {
                float v[12] = { 0, 0, 0,
                    (float)t.a.x, (float)t.a.y, (float)t.a.z, (float)t.b.x, (float)t.b.y, (float)t.b.z,
                    (float)t.c.x, (float)t.c.y, (float)t.c.z };
                uint16_t z = 0;
                fwrite(v, 4, 12, f);
                fwrite(&z, 2, 1, f);
            }
            fclose(f);
        }
    }
    return closed;
}

bool IsStepFile(const Platform::Path &filename) {
    std::string ext = filename.Extension();
    for(char &c : ext) c = (char)tolower((unsigned char)c);
    // (.brp: an OpenCASCADE shape, as FreeCAD keeps a feature's result; see
    // importfcstd.cpp.)
    return ext == "step" || ext == "stp" || ext == "brp";
}

//-----------------------------------------------------------------------------
// A check to run from the command line (SOLVESPACE_STEPCHECK names a
// converted file): reads it as above, says what came of it, and cuts a
// corner off it to see that the result is still a solid.
//-----------------------------------------------------------------------------
int StepSelfCheck(const char *convertedPath) {
    std::string data;
    if(!ReadFile(Platform::Path::From(convertedPath), &data)) {
        fprintf(stderr, "stepcheck: can't read %s\n", convertedPath);
        return 2;
    }
    EntityList el = {};
    SMesh m = {};
    SShell sh = {};
    StepResult res;
    SMesh keep = {};
    res.keepMesh = &keep;
    // The chord tolerance is worked out from the model when a sketch is
    // generated; here there is none yet.
    {
        std::istringstream f(data);
        std::string line;
        double x0, y0, z0, x1, y1, z1;
        while(std::getline(f, line)) {
            if(line.compare(0, 2, "B ") == 0) {
                sscanf(line.c_str() + 2, "%lf %lf %lf %lf %lf %lf", &x0, &y0, &z0, &x1, &y1, &z1);
                Vector d = { x1 - x0, y1 - y0, z1 - z0 };
                SS.chordTolCalculated = std::max(1e-4, d.Magnitude()*0.001);
                break;
            }
        }
    }
    if(!ReadConverted(data, &el, &m, &sh, &res)) {
        fprintf(stderr, "stepcheck: can't use %s\n", convertedPath);
        return 2;
    }
    printf("entities: %d points, %d lines, %d circles/arcs, %d faces (%d in all)\n",
           res.points, res.lines, res.circles, res.faces, el.n);
    printf("exact: given %d, used %d%s%s; %d surfaces, %d curves; naked edges %d; volume %.6g against the mesh's %.6g\n",
           (int)res.exactGiven, (int)res.exactUsed, res.whyNot.empty() ? "" : ": ",
           res.whyNot.c_str(), res.surfaces, res.curves, res.naked, res.shellVolume, res.meshVolume);
    if(!res.exactUsed) {
        int naked = 0;
        bool closed = MeshIsClosed(&m, &naked);
        printf("mesh: %d triangles, volume %.6g, closed %d\n", m.l.n, m.CalculateVolume(),
               (int)closed);
        return 1;
    }

    SMesh own = {};
    sh.TriangulateInto(&own);
    int faced = 0;
    for(SSurface &ss : sh.surface) if(ss.face != 0) faced++;
    printf("shell mesh: %d triangles, volume %.6g; %d surfaces have a face\n",
           own.l.n, own.CalculateVolume(), faced);

    // The cut: a box over the corner at the top of the bounding box.
    Vector lo = { VERY_POSITIVE, VERY_POSITIVE, VERY_POSITIVE },
           hi = { VERY_NEGATIVE, VERY_NEGATIVE, VERY_NEGATIVE };
    for(STriangle &tr : own.l) {
        for(Vector p : { tr.a, tr.b, tr.c }) {
            lo.x = std::min(lo.x, p.x); lo.y = std::min(lo.y, p.y); lo.z = std::min(lo.z, p.z);
            hi.x = std::max(hi.x, p.x); hi.y = std::max(hi.y, p.y); hi.z = std::max(hi.z, p.z);
        }
    }
    Vector c = lo.Plus(hi).ScaledBy(0.5), d = hi.Minus(lo);
    // Offsets that aren't round numbers, so the box's faces don't lie in
    // the part's.
    Vector a = { c.x + d.x*0.137, c.y + d.y*0.171, 0 };
    Vector b = { hi.x + d.x*0.3 + 1, hi.y + d.y*0.3 + 1, 0 };
    SBezierList sbl = {};
    SBezier s;
    // (Clockwise seen from +z: the way round that gives sides facing out.)
    s = SBezier::From(Vector::From(a.x, a.y, 0), Vector::From(a.x, b.y, 0)); sbl.l.Add(&s);
    s = SBezier::From(Vector::From(a.x, b.y, 0), Vector::From(b.x, b.y, 0)); sbl.l.Add(&s);
    s = SBezier::From(Vector::From(b.x, b.y, 0), Vector::From(b.x, a.y, 0)); sbl.l.Add(&s);
    s = SBezier::From(Vector::From(b.x, a.y, 0), Vector::From(a.x, a.y, 0)); sbl.l.Add(&s);
    SPolygon poly = {};
    bool allClosed = false;
    SEdge errorAt = {};
    SBezierLoopSet sbls = SBezierLoopSet::From(&sbl, &poly, SS.ChordTolMm(), &allClosed,
                                               &errorAt, NULL);
    sbls.normal = sbls.normal.ScaledBy(-1);
    SShell box = {};
    box.MakeFromExtrusionOf(&sbls, Vector::From(0, 0, c.z + d.z*0.113),
                            Vector::From(0, 0, hi.z + d.z*0.3 + 1), RgbaColor::From(200, 60, 60));
    {
        SMesh bm = {};
        box.TriangulateInto(&bm);
        printf("cutter: normal %.3g %.3g %.3g, %d loops, %d surfaces, volume %.6g\n",
               sbls.normal.x, sbls.normal.y, sbls.normal.z, sbls.l.n, box.surface.n,
               bm.CalculateVolume());
        bm.Clear();
    }
    if(getenv("SOLVESPACE_STEPNATIVE") != NULL && *getenv("SOLVESPACE_STEPNATIVE") != 0) {
        // Instead of the linked shell, one of our own the size of its box.
        SBezierList nl = {};
        s = SBezier::From(Vector::From(lo.x, lo.y, 0), Vector::From(lo.x, hi.y, 0)); nl.l.Add(&s);
        s = SBezier::From(Vector::From(lo.x, hi.y, 0), Vector::From(hi.x, hi.y, 0)); nl.l.Add(&s);
        s = SBezier::From(Vector::From(hi.x, hi.y, 0), Vector::From(hi.x, lo.y, 0)); nl.l.Add(&s);
        s = SBezier::From(Vector::From(hi.x, lo.y, 0), Vector::From(lo.x, lo.y, 0)); nl.l.Add(&s);
        SPolygon np = {};
        SBezierLoopSet ns = SBezierLoopSet::From(&nl, &np, SS.ChordTolMm(), &allClosed, &errorAt, NULL);
        ns.normal = ns.normal.ScaledBy(-1);
        sh.Clear();
        sh.MakeFromExtrusionOf(&ns, Vector::From(0, 0, lo.z), Vector::From(0, 0, hi.z),
                               RgbaColor::From(90, 120, 140));
    }
    if(getenv("SOLVESPACE_STEPDEBUG")) {
        for(int op = 0; op < 3; op++) {
            SShell r = {};
            if(op == 0) r.MakeFromUnionOf(&sh, &box);
            if(op == 1) r.MakeFromIntersectionOf(&sh, &box);
            if(op == 2) r.MakeFromDifferenceOf(&box, &sh);
            SMesh rm = {};
            r.TriangulateInto(&rm);
            int nk = 0;
            bool cl = rm.l.n > 0 && MeshIsClosed(&rm, &nk);
            int inter = 0;
            for(SCurve &sc : r.curve) if(sc.source == SCurve::Source::INTERSECTION) inter++;
            printf("op %d: failed %d, %d surfaces, %d curves (%d from intersections), volume %.6g, closed %d\n", op,
                   (int)r.booleanFailed, r.surface.n, r.curve.n, inter, rm.CalculateVolume(), (int)cl);
            for(SSurface &ss : r.surface) {
                Vector mx, mn; ss.GetAxisAlignedBounding(&mx, &mn);
                printf("   srf %d: trims %d, box %.3g..%.3g %.3g..%.3g %.3g..%.3g\n", (int)ss.h.v, ss.trim.n, mn.x, mx.x, mn.y, mx.y, mn.z, mx.z);
            }
        }
    }
    if(getenv("SOLVESPACE_STEPDEBUG")) {
        for(int which = 0; which < 2; which++) {
            SShell *shell = which == 0 ? &sh : &box;
            Vector mid = {};
            int n = 0;
            for(SSurface &ss : shell->surface) { mid = mid.Plus(ss.PointAt(0.5, 0.5)); n++; }
            mid = mid.ScaledBy(1.0/n);
            for(SSurface &ss : shell->surface) {
                Vector at = ss.PointAt(0.5, 0.5), nn = ss.NormalAt(0.5, 0.5).WithMagnitude(1);
                printf("   %s srf %d: normal %.2f %.2f %.2f, outward %d\n", which ? "cutter" : "part",
                       (int)ss.h.v, nn.x, nn.y, nn.z, (int)(nn.Dot(at.Minus(mid)) > 0));
            }
        }
    }
    SShell cut = {};
    cut.MakeFromDifferenceOf(&sh, &box);
    SMesh cm = {};
    cut.TriangulateInto(&cm);
    int naked = 0;
    bool closed = cm.l.n > 0 && MeshIsClosed(&cm, &naked);
    printf("cut: boolean failed %d, %d surfaces, %d triangles, volume %.6g, closed %d (naked %d)\n",
           (int)cut.booleanFailed, cut.surface.n, cm.l.n, cm.CalculateVolume(), (int)closed, naked);
    // And the same cut the way a group does it when that one is no good:
    // on the converter's triangles.
    {
        SMesh bm = {}, raw = {}, fin = {};
        box.TriangulateInto(&bm);
        SMesh *part = keep.IsEmpty() ? &m : &keep;
        raw.MakeFromDifferenceOf(part, &bm);
        raw.RemoveDegenerateTriangles();
        SKdNode *root = SKdNode::From(&raw);
        root->SnapToMesh(&raw);
        root->MakeMeshInto(&fin);
        printf("meshcut: %d triangles, volume %.6g, open edges at 1e-6 %d, at 1e-4 %d\n",
               fin.l.n, fabs(fin.CalculateVolume()), OpenEdges(&fin, 1e-6), OpenEdges(&fin, 1e-4));
    }
    return (closed && !cut.booleanFailed) ? 0 : 3;
}

} // namespace SolveSpace
