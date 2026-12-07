//-----------------------------------------------------------------------------
// Import a sketch from a FreeCAD document (.FCStd) into the active workplane,
// with its constraints, so that it stays editable.
//
// An .FCStd file is a zip archive; Document.xml in it describes every object.
// A Sketcher::SketchObject holds its geometry (lines, circles, arcs, points)
// and its constraints, in the sketch's own 2D coordinates. FreeCAD saves the
// sketch solved, so the geometry is placed exactly; each dimension takes its
// value from that geometry (and is checked against FreeCAD's stored value),
// which keeps the imported sketch consistent whatever FreeCAD's sign and
// supplementary-angle conventions are.
//
// RISC OS port (SolveSpace 3.3-riscos). MIT licence, like the rest of the
// port's own files.
//-----------------------------------------------------------------------------
#include <deque>
#include <climits>
#include <set>
#include "solvespace.h"
#include <zlib.h>
#include <sys/stat.h>

namespace SolveSpace {

namespace {

//-----------------------------------------------------------------------------
// The zip archive: just enough to read one member (stored or deflated).
//-----------------------------------------------------------------------------
uint32_t Le16(const std::string &d, size_t at) {
    return (uint8_t)d[at] | ((uint8_t)d[at + 1] << 8);
}
uint32_t Le32(const std::string &d, size_t at) {
    return Le16(d, at) | (Le16(d, at + 2) << 16);
}

bool ZipMember(const std::string &zip, const std::string &wanted, std::string *out) {
    if(zip.size() < 22) return false;
    // The end of central directory record is in the last 64 KB + 22 bytes.
    size_t end = std::string::npos;
    size_t lowest = zip.size() > 65557 ? zip.size() - 65557 : 0;
    for(size_t at = zip.size() - 22; ; at--) {
        if(Le32(zip, at) == 0x06054b50) { end = at; break; }
        if(at == lowest) break;
    }
    if(end == std::string::npos) return false;
    size_t entries = Le16(zip, end + 10);
    size_t at = Le32(zip, end + 16);
    for(size_t i = 0; i < entries; i++) {
        if(at + 46 > zip.size() || Le32(zip, at) != 0x02014b50) return false;
        uint32_t method = Le16(zip, at + 10);
        size_t packed   = Le32(zip, at + 20);
        size_t size     = Le32(zip, at + 24);
        size_t nameLen  = Le16(zip, at + 28);
        size_t extraLen = Le16(zip, at + 30);
        size_t noteLen  = Le16(zip, at + 32);
        size_t local    = Le32(zip, at + 42);
        if(at + 46 + nameLen > zip.size()) return false;
        std::string name = zip.substr(at + 46, nameLen);
        at += 46 + nameLen + extraLen + noteLen;
        if(name != wanted) continue;

        if(local + 30 > zip.size() || Le32(zip, local) != 0x04034b50) return false;
        size_t data = local + 30 + Le16(zip, local + 26) + Le16(zip, local + 28);
        if(data + packed > zip.size()) return false;
        if(method == 0) {
            *out = zip.substr(data, packed);
            return true;
        }
        if(method != 8) return false;
        out->assign(size, '\0');
        z_stream zs = {};
        if(inflateInit2(&zs, -MAX_WBITS) != Z_OK) return false;
        zs.next_in   = (Bytef *)&zip[data];
        zs.avail_in  = (uInt)packed;
        zs.next_out  = (Bytef *)&(*out)[0];
        zs.avail_out = (uInt)size;
        int result = inflate(&zs, Z_FINISH);
        inflateEnd(&zs);
        return result == Z_STREAM_END && zs.total_out == size;
    }
    return false;
}

//-----------------------------------------------------------------------------
// The XML: a small scanner for tags and their attributes; text isn't needed.
//-----------------------------------------------------------------------------
struct Tag {
    std::string name;
    std::map<std::string, std::string> attrs;
    bool closing = false;       // </name>
    bool empty   = false;       // <name ... />

    std::string Get(const char *key, const char *otherwise = "") const {
        auto it = attrs.find(key);
        return it == attrs.end() ? otherwise : it->second;
    }
    double Num(const char *key, double otherwise = 0.0) const {
        auto it = attrs.find(key);
        return it == attrs.end() ? otherwise : strtod(it->second.c_str(), NULL);
    }
    int Int(const char *key, int otherwise = 0) const {
        auto it = attrs.find(key);
        return it == attrs.end() ? otherwise : (int)strtol(it->second.c_str(), NULL, 10);
    }
};

std::string XmlUnescape(const std::string &s) {
    if(s.find('&') == std::string::npos) return s;
    std::string out;
    for(size_t i = 0; i < s.size(); i++) {
        if(s[i] != '&') { out += s[i]; continue; }
        size_t semi = s.find(';', i);
        if(semi == std::string::npos) { out += s[i]; continue; }
        std::string ent = s.substr(i + 1, semi - i - 1);
        if(ent == "amp") out += '&';
        else if(ent == "lt") out += '<';
        else if(ent == "gt") out += '>';
        else if(ent == "quot") out += '"';
        else if(ent == "apos") out += '\'';
        else if(!ent.empty() && ent[0] == '#') {
            long code = (ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X'))
                        ? strtol(ent.c_str() + 2, NULL, 16) : strtol(ent.c_str() + 1, NULL, 10);
            if(code < 0x80) out += (char)code;
            else if(code < 0x800) {
                out += (char)(0xC0 | (code >> 6));
                out += (char)(0x80 | (code & 0x3F));
            } else {
                out += (char)(0xE0 | (code >> 12));
                out += (char)(0x80 | ((code >> 6) & 0x3F));
                out += (char)(0x80 | (code & 0x3F));
            }
        } else { out += '&' + ent + ';'; }
        i = semi;
    }
    return out;
}

// The next tag at or after *at; false at the end.
bool NextTag(const std::string &x, size_t *at, Tag *tag) {
    for(;;) {
        size_t lt = x.find('<', *at);
        if(lt == std::string::npos) return false;
        if(x.compare(lt, 4, "<!--") == 0) {
            size_t e = x.find("-->", lt);
            if(e == std::string::npos) return false;
            *at = e + 3;
            continue;
        }
        if(x.compare(lt, 2, "<?") == 0 || x.compare(lt, 2, "<!") == 0) {
            size_t e = x.find('>', lt);
            if(e == std::string::npos) return false;
            *at = e + 1;
            continue;
        }
        size_t i = lt + 1;
        *tag = Tag();
        if(i < x.size() && x[i] == '/') { tag->closing = true; i++; }
        size_t n = i;
        while(i < x.size() && !isspace((unsigned char)x[i]) && x[i] != '>' && x[i] != '/') i++;
        tag->name = x.substr(n, i - n);
        for(;;) {
            while(i < x.size() && isspace((unsigned char)x[i])) i++;
            if(i >= x.size()) return false;
            if(x[i] == '>') { i++; break; }
            if(x[i] == '/') { tag->empty = true; i++; continue; }
            size_t k = i;
            while(i < x.size() && x[i] != '=' && x[i] != '>' && !isspace((unsigned char)x[i])) i++;
            std::string key = x.substr(k, i - k);
            while(i < x.size() && isspace((unsigned char)x[i])) i++;
            if(i < x.size() && x[i] == '=') {
                i++;
                while(i < x.size() && isspace((unsigned char)x[i])) i++;
                if(i >= x.size()) return false;
                char q = x[i];
                if(q == '"' || q == '\'') {
                    size_t e = x.find(q, i + 1);
                    if(e == std::string::npos) return false;
                    tag->attrs[key] = XmlUnescape(x.substr(i + 1, e - i - 1));
                    i = e + 1;
                }
            } else if(!key.empty()) {
                tag->attrs[key] = "";
            }
        }
        *at = i;
        return true;
    }
}

//-----------------------------------------------------------------------------
// What we keep of a sketch.
//-----------------------------------------------------------------------------
enum class GeoKind { NONE, LINE, CIRCLE, ARC, POINT, OTHER };

struct FcGeo {
    GeoKind     kind = GeoKind::NONE;
    std::string typeName;
    bool        construction = false;
    double      x0 = 0, y0 = 0, x1 = 0, y1 = 0;     // line ends, or the point
    double      cx = 0, cy = 0, r = 0;               // circle and arc
    double      startAngle = 0, endAngle = 0;        // arc, radians
    bool        reversed = false;                    // normal along -Z
};

struct FcConstraint {
    int    type = 0;
    double value = 0;
    int    first = -2000, firstPos = 0;
    int    second = -2000, secondPos = 0;
    int    third = -2000, thirdPos = 0;
    bool   driving = true;
    bool   active = true;
};

struct FcPlacement {
    Vector     pos = Vector::From(0, 0, 0);
    Quaternion q   = Quaternion::From(1, 0, 0, 0);
};

FcPlacement PlacementFrom(const Tag &t) {
    FcPlacement p;
    p.pos = Vector::From(t.Num("Px"), t.Num("Py"), t.Num("Pz"));
    // FreeCAD keeps a rotation as x, y, z, w.
    if(t.attrs.count("Q3")) {
        p.q = Quaternion::From(t.Num("Q3"), t.Num("Q0"), t.Num("Q1"), t.Num("Q2"));
    } else if(t.attrs.count("A")) {
        Vector axis = Vector::From(t.Num("Ox"), t.Num("Oy"), t.Num("Oz", 1.0));
        p.q = Quaternion::From(axis.WithMagnitude(1), t.Num("A"));
    }
    if(p.q.Magnitude() < 1e-9) p.q = Quaternion::From(1, 0, 0, 0);
    p.q = p.q.WithMagnitude(1);
    return p;
}

// Every object in the document, with the first value tag of each property.
struct FcObject {
    std::string                 type, name, label;
    std::map<std::string, Tag>  props;
    // The tags inside short properties (link lists, a LinkSub's sub-element).
    std::map<std::string, std::vector<Tag>> inner;

    std::string Sub(const char *name) const {
        auto it = inner.find(name);
        if(it == inner.end()) return "";
        for(const Tag &t : it->second) if(t.name == "Sub") return t.Get("value");
        return "";
    }
    std::vector<std::string> Links(const char *name) const {
        std::vector<std::string> r;
        auto it = inner.find(name);
        if(it == inner.end()) return r;
        for(const Tag &t : it->second) {
            if(t.name == "Link" && !t.Get("value").empty()) r.push_back(t.Get("value"));
            else if(t.name == "Link" && !t.Get("obj").empty()) r.push_back(t.Get("obj"));
        }
        return r;
    }

    const Tag *Prop(const char *name) const {
        auto it = props.find(name);
        return it == props.end() ? NULL : &it->second;
    }
    double Num(const char *name, double otherwise = 0) const {
        const Tag *t = Prop(name);
        return t ? t->Num("value", otherwise) : otherwise;
    }
    bool Bool(const char *name) const {
        const Tag *t = Prop(name);
        return t && t->Get("value") == "true";
    }
    std::string Link(const char *name) const {
        const Tag *t = Prop(name);
        return t ? t->Get("value") : "";
    }
    bool VectorOf(const char *name, Vector *v) const {
        const Tag *t = Prop(name);
        if(!t || !t->attrs.count("valueX")) return false;
        *v = Vector::From(t->Num("valueX"), t->Num("valueY"), t->Num("valueZ"));
        return true;
    }
};

struct FcSketch {
    std::string               name, label;
    FcPlacement               placement;
    std::vector<FcGeo>        geometry;
    std::vector<FcGeo>        external;  // index 0 is GeoId -1 (the H axis), 1 is -2 ...
    std::vector<FcConstraint> constraints;
};

const int GEO_UNDEF = -2000;

const char *ConstraintName(int type) {
    static const char *names[] = {
        "none", "coincident", "horizontal", "vertical", "parallel", "tangent",
        "distance", "horizontal distance", "vertical distance", "angle",
        "perpendicular", "radius", "equal", "point on object", "symmetric",
        "internal alignment", "Snell's law", "block", "diameter", "weight",
        "group", "text",
    };
    if(type >= 0 && type < (int)(sizeof(names) / sizeof(names[0]))) return names[type];
    return "unknown";
}

bool ReadFcGeometry(const std::string &x, size_t *at, const Tag &open, FcGeo *g) {
    g->typeName = open.Get("type");
    if(open.empty) return true;
    Tag t;
    while(NextTag(x, at, &t)) {
        if(t.closing && t.name == "Geometry") return true;
        if(t.name == "Construction") {
            if(t.Int("value") != 0) g->construction = true;
        } else if(t.name == "GeoExtension" && t.Get("type") == "Sketcher::SketchGeometryExtension" &&
                  !getenv("SOLVESPACE_FCSTDNOGEOEXT")) {
            // FreeCAD 0.19 on: construction is bit 1 of geometryModeFlags,
            // a bit string written most significant bit first (the
            // <Construction> element stays false). Internal alignment
            // geometry (an ellipse's axes, say) is construction too.
            std::string flags = t.Get("geometryModeFlags");
            if(flags.size() >= 2 && flags[flags.size() - 2] == '1') g->construction = true;
            if(t.Int("internalGeometryType") != 0) g->construction = true;
        } else if(t.name == "LineSegment") {
            g->kind = GeoKind::LINE;
            g->x0 = t.Num("StartX"); g->y0 = t.Num("StartY");
            g->x1 = t.Num("EndX");   g->y1 = t.Num("EndY");
        } else if(t.name == "Circle") {
            g->kind = GeoKind::CIRCLE;
            g->cx = t.Num("CenterX"); g->cy = t.Num("CenterY"); g->r = t.Num("Radius");
            g->reversed = t.Num("NormalZ", 1.0) < 0;
        } else if(t.name == "ArcOfCircle") {
            g->kind = GeoKind::ARC;
            g->cx = t.Num("CenterX"); g->cy = t.Num("CenterY"); g->r = t.Num("Radius");
            double xu = t.Num("AngleXU");
            g->startAngle = xu + t.Num("StartAngle");
            g->endAngle   = xu + t.Num("EndAngle");
            g->reversed = t.Num("NormalZ", 1.0) < 0;
        } else if(t.name == "GeomPoint") {
            g->kind = GeoKind::POINT;
            g->x0 = t.Num("X"); g->y0 = t.Num("Y");
        } else if(!t.closing && g->kind == GeoKind::NONE &&
                  (t.name == "Ellipse" || t.name == "ArcOfEllipse" || t.name == "Hyperbola" ||
                   t.name == "ArcOfHyperbola" || t.name == "Parabola" ||
                   t.name == "ArcOfParabola" || t.name == "BSplineCurve")) {
            g->kind = GeoKind::OTHER;
        }
    }
    return false;
}

// Reads Document.xml: every Sketcher::SketchObject, in the document's order.
bool ReadFcDocument(const std::string &x, std::vector<FcSketch> *sketches,
                    std::vector<FcObject> *objects = NULL) {
    std::map<std::string, std::string> typeOf;
    std::map<std::string, size_t> indexOf;
    std::map<std::string, size_t> objectIndex;
    std::vector<FcObject> scratch;
    if(objects == NULL) objects = &scratch;
    FcObject *object = NULL;
    bool propertyValueSeen = false;
    size_t at = 0;
    Tag t;
    bool inObjects = false, inData = false;
    FcSketch *current = NULL;
    std::string property;
    while(NextTag(x, &at, &t)) {
        if(t.name == "Objects")    { inObjects = !t.closing && !t.empty; continue; }
        if(t.name == "ObjectData") { inData    = !t.closing && !t.empty; continue; }
        if(inObjects && t.name == "Object" && !t.closing) {
            typeOf[t.Get("name")] = t.Get("type");
            objectIndex[t.Get("name")] = objects->size();
            FcObject o;
            o.type = t.Get("type");
            o.name = o.label = t.Get("name");
            objects->push_back(o);
            if(t.Get("type") == "Sketcher::SketchObject") {
                indexOf[t.Get("name")] = sketches->size();
                FcSketch s;
                s.name = s.label = t.Get("name");
                sketches->push_back(s);
            }
            continue;
        }
        if(!inData) continue;
        if(t.name == "Object") {
            if(t.closing) { current = NULL; object = NULL; continue; }
            auto it = indexOf.find(t.Get("name"));
            current = (it == indexOf.end()) ? NULL : &(*sketches)[it->second];
            auto oi = objectIndex.find(t.Get("name"));
            object = (oi == objectIndex.end()) ? NULL : &(*objects)[oi->second];
            continue;
        }
        if(t.name == "Property") {
            property = t.closing ? "" : t.Get("name");
            propertyValueSeen = false;
            continue;
        }
        if(object != NULL && !property.empty() && propertyValueSeen && !t.closing) {
            std::vector<Tag> &in = object->inner[property];
            if(in.size() < 64) in.push_back(t);
        }
        if(object != NULL && !property.empty() && !propertyValueSeen && !t.closing) {
            object->props[property] = t;
            propertyValueSeen = true;
            if(property == "Label" && t.name == "String") object->label = t.Get("value");
        }
        if(current == NULL) continue;
        if(property == "Placement" && t.name == "PropertyPlacement") {
            current->placement = PlacementFrom(t);
        }
        if(property == "Label" && t.name == "String") {
            current->label = t.Get("value");
        } else if((property == "Geometry" || property == "ExternalGeo") &&
                  t.name == "Geometry" && !t.closing) {
            FcGeo g;
            if(!ReadFcGeometry(x, &at, t, &g)) return false;
            (property == "Geometry" ? current->geometry : current->external).push_back(g);
        } else if(property == "Constraints" && t.name == "Constrain") {
            FcConstraint c;
            c.type      = t.Int("Type");
            c.value     = t.Num("Value");
            c.first     = t.Int("First", GEO_UNDEF);
            c.firstPos  = t.Int("FirstPos");
            c.second    = t.Int("Second", GEO_UNDEF);
            c.secondPos = t.Int("SecondPos");
            c.third     = t.Int("Third", GEO_UNDEF);
            c.thirdPos  = t.Int("ThirdPos");
            c.driving   = t.Int("IsDriving", 1) != 0;
            c.active    = t.Int("IsActive", 1) != 0;
            current->constraints.push_back(c);
        }
    }
    return true;
}

//-----------------------------------------------------------------------------
// Putting a sketch into the active workplane.
//-----------------------------------------------------------------------------
class FcImporter {
public:
    const FcSketch &sk;
    hEntity  wrkpl;
    Vector   origin, u, v;
    Quaternion normal;

    struct Made {
        GeoKind  kind = GeoKind::NONE;
        hRequest hr = {};
        bool     swapped = false;   // FreeCAD's start is our end (a reversed arc)
    };
    std::vector<Made> made, madeExternal;
    std::vector<std::pair<hEntity, Vector>> expected;   // where FreeCAD put each point
    hRequest hAxis = {}, vAxis = {};

    unsigned linesMade = 0, circlesMade = 0, arcsMade = 0, pointsMade = 0, otherGeometry = 0;
    unsigned carried = 0, references = 0, inactive = 0, valueMismatches = 0;
    unsigned skipped = 0;
    std::map<std::string, unsigned> notCarried;

    FcImporter(const FcSketch &s) : sk(s) {}

    Vector At(double x, double y) const {
        return origin.Plus(u.ScaledBy(x)).Plus(v.ScaledBy(y));
    }

    Made MakeGeometry(const FcGeo &g) {
        Made m;
        m.kind = g.kind;
        switch(g.kind) {
            case GeoKind::LINE: {
                m.hr = SS.GW.AddRequest(Request::Type::LINE_SEGMENT, /*rememberForUndo=*/false);
                SK.GetEntity(m.hr.entity(1))->PointForceTo(At(g.x0, g.y0));
                SK.GetEntity(m.hr.entity(2))->PointForceTo(At(g.x1, g.y1));
                expected.push_back({ m.hr.entity(1), At(g.x0, g.y0) });
                expected.push_back({ m.hr.entity(2), At(g.x1, g.y1) });
                linesMade++;
                break;
            }
            case GeoKind::CIRCLE: {
                m.hr = SS.GW.AddRequest(Request::Type::CIRCLE, /*rememberForUndo=*/false);
                SK.GetEntity(m.hr.entity(1))->PointForceTo(At(g.cx, g.cy));
                SK.GetEntity(m.hr.entity(32))->NormalForceTo(normal);
                SK.GetEntity(m.hr.entity(64))->DistanceForceTo(g.r);
                expected.push_back({ m.hr.entity(1), At(g.cx, g.cy) });
                circlesMade++;
                break;
            }
            case GeoKind::ARC: {
                m.hr = SS.GW.AddRequest(Request::Type::ARC_OF_CIRCLE, /*rememberForUndo=*/false);
                // In the sketch's frame an arc runs anticlockwise from its start
                // angle to its end angle; with its normal along -Z it runs
                // clockwise, so our anticlockwise arc starts at its end.
                double sa = g.startAngle, ea = g.endAngle;
                double sy = g.reversed ? -1.0 : 1.0;
                Vector s = At(g.cx + g.r * cos(sa), g.cy + sy * g.r * sin(sa));
                Vector e = At(g.cx + g.r * cos(ea), g.cy + sy * g.r * sin(ea));
                if(g.reversed) { std::swap(s, e); m.swapped = true; }
                SK.GetEntity(m.hr.entity(1))->PointForceTo(At(g.cx, g.cy));
                SK.GetEntity(m.hr.entity(2))->PointForceTo(s);
                SK.GetEntity(m.hr.entity(3))->PointForceTo(e);
                expected.push_back({ m.hr.entity(1), At(g.cx, g.cy) });
                expected.push_back({ m.hr.entity(2), s });
                expected.push_back({ m.hr.entity(3), e });
                arcsMade++;
                break;
            }
            case GeoKind::POINT: {
                m.hr = SS.GW.AddRequest(Request::Type::DATUM_POINT, /*rememberForUndo=*/false);
                SK.GetEntity(m.hr.entity(0))->PointForceTo(At(g.x0, g.y0));
                expected.push_back({ m.hr.entity(0), At(g.x0, g.y0) });
                pointsMade++;
                break;
            }
            default:
                otherGeometry++;
                m.kind = GeoKind::NONE;
                return m;
        }
        SK.GetRequest(m.hr)->construction = g.construction;
        return m;
    }

    // A construction line along one of the sketch's axes, fixed in place, for
    // constraints that refer to the axes.
    hRequest AxisLine(bool vertical) {
        hRequest &hr = vertical ? vAxis : hAxis;
        if(hr.v != 0) return hr;
        hr = SS.GW.AddRequest(Request::Type::LINE_SEGMENT, /*rememberForUndo=*/false);
        SK.GetEntity(hr.entity(1))->PointForceTo(At(0, 0));
        SK.GetEntity(hr.entity(2))->PointForceTo(vertical ? At(0, 10) : At(10, 0));
        SK.GetRequest(hr)->construction = true;
        Constraint::Constrain(Constraint::Type::WHERE_DRAGGED, hr.entity(1),
                              Entity::NO_ENTITY, Entity::NO_ENTITY);
        Constraint::Constrain(Constraint::Type::WHERE_DRAGGED, hr.entity(2),
                              Entity::NO_ENTITY, Entity::NO_ENTITY);
        return hr;
    }

    // What a FreeCAD GeoId refers to: its kind, and the request made for it.
    const Made *Lookup(int geoId, Made *axis) {
        if(geoId >= 0) {
            if(geoId >= (int)made.size() || made[geoId].kind == GeoKind::NONE) return NULL;
            return &made[geoId];
        }
        if(geoId == -1 || geoId == -2) {
            axis->kind = GeoKind::LINE;
            axis->hr = AxisLine(/*vertical=*/geoId == -2);
            return axis;
        }
        if(geoId <= -3 && geoId != GEO_UNDEF) {
            size_t i = (size_t)(-geoId - 1);
            if(i >= madeExternal.size() || madeExternal[i].kind == GeoKind::NONE) return NULL;
            return &madeExternal[i];
        }
        return NULL;
    }

    // The edge entity of a GeoId, or NO_ENTITY.
    hEntity Edge(int geoId, GeoKind *kind = NULL) {
        Made axis;
        const Made *m = Lookup(geoId, &axis);
        if(m == NULL || m->kind == GeoKind::POINT) return Entity::NO_ENTITY;
        if(kind) *kind = m->kind;
        return m->hr.entity(0);
    }

    // The point entity of {GeoId, PointPos} (1 start, 2 end, 3 centre), or NO_ENTITY.
    hEntity Point(int geoId, int pos) {
        if(geoId == -1 && pos == 1) {                    // the sketch's origin
            return SK.GetEntity(wrkpl)->point[0];
        }
        Made axis;
        const Made *m = Lookup(geoId, &axis);
        if(m == NULL) return Entity::NO_ENTITY;
        switch(m->kind) {
            case GeoKind::LINE:
                if(pos == 1) return m->hr.entity(1);
                if(pos == 2) return m->hr.entity(2);
                return Entity::NO_ENTITY;
            case GeoKind::CIRCLE:
                return pos == 3 ? m->hr.entity(1) : Entity::NO_ENTITY;
            case GeoKind::ARC:
                if(pos == 3) return m->hr.entity(1);
                if(pos == 1) return m->hr.entity(m->swapped ? 3 : 2);
                if(pos == 2) return m->hr.entity(m->swapped ? 2 : 3);
                return Entity::NO_ENTITY;
            case GeoKind::POINT:
                return pos == 1 ? m->hr.entity(0) : Entity::NO_ENTITY;
            default:
                return Entity::NO_ENTITY;
        }
    }

    // Whether {GeoId, pos} is the end (not the start) of a curve in our terms.
    bool IsFinish(int geoId, int pos) {
        Made axis;
        const Made *m = Lookup(geoId, &axis);
        bool finish = (pos == 2);
        if(m != NULL && m->swapped) finish = !finish;
        return finish;
    }

    void Skip(const FcConstraint &c) {
        notCarried[ConstraintName(c.type)]++;
        skipped++;
    }

    // A dimension: its value comes from the geometry; FreeCAD's is the check.
    void Dimension(hConstraint hc, const FcConstraint &c, double expected,
                   bool isAngle = false) {
        Constraint *k = SK.GetConstraint(hc);
        k->ModifyToSatisfy(&SK);
        if(!c.driving) {
            k->reference = true;
            references++;
        }
        double got = k->valA;
        bool ok;
        if(isAngle) {
            double deg = expected * 180.0 / PI;
            ok = fabs(fabs(got) - fabs(deg)) < 0.01 || fabs(fabs(got) - fabs(180.0 - fabs(deg))) < 0.01
              || fabs(fabs(got) - fabs(360.0 - fabs(deg))) < 0.01;
        } else {
            ok = fabs(fabs(got) - fabs(expected)) < 1e-4 * std::max(1.0, fabs(expected));
        }
        if(!ok) valueMismatches++;
    }

    hConstraint Constrain(Constraint::Type type, hEntity ptA, hEntity ptB,
                          hEntity entA = Entity::NO_ENTITY, hEntity entB = Entity::NO_ENTITY,
                          bool other = false, bool other2 = false) {
        return Constraint::Constrain(type, ptA, ptB, entA, entB, other, other2);
    }

    void MakeConstraint(const FcConstraint &c) {
        using T = Constraint::Type;
        const hEntity NONE = Entity::NO_ENTITY;
        GeoKind kA = GeoKind::NONE, kB = GeoKind::NONE;
        bool twoPoints = c.firstPos != 0 && c.secondPos != 0 && c.second != GEO_UNDEF;

        switch(c.type) {
            case 1: {                                                 // coincident
                hEntity a = Point(c.first, c.firstPos), b = Point(c.second, c.secondPos);
                if(a == NONE || b == NONE) return Skip(c);
                Constrain(T::POINTS_COINCIDENT, a, b);
                return;
            }
            case 2: case 3: {                                         // horizontal, vertical
                T type = (c.type == 2) ? T::HORIZONTAL : T::VERTICAL;
                if(c.second == GEO_UNDEF) {
                    hEntity line = Edge(c.first, &kA);
                    if(line == NONE || kA != GeoKind::LINE) return Skip(c);
                    Constrain(type, NONE, NONE, line);
                } else {
                    hEntity a = Point(c.first, c.firstPos), b = Point(c.second, c.secondPos);
                    if(a == NONE || b == NONE) return Skip(c);
                    Constrain(type, a, b);
                }
                return;
            }
            case 4: {                                                 // parallel
                hEntity a = Edge(c.first, &kA), b = Edge(c.second, &kB);
                if(a == NONE || b == NONE || kA != GeoKind::LINE || kB != GeoKind::LINE)
                    return Skip(c);
                Constrain(T::PARALLEL, NONE, NONE, a, b);
                return;
            }
            case 10: {                                                // perpendicular
                hEntity a = Edge(c.first, &kA), b = Edge(c.second, &kB);
                if(a == NONE || b == NONE) return Skip(c);
                bool roundA = (kA == GeoKind::CIRCLE || kA == GeoKind::ARC);
                bool roundB = (kB == GeoKind::CIRCLE || kB == GeoKind::ARC);
                if(!twoPoints && (roundA != roundB) &&
                   (kA == GeoKind::LINE || kB == GeoKind::LINE)) {
                    // A line perpendicular to a circle or arc runs through its centre.
                    int round = roundA ? c.first : c.second;
                    hEntity line = roundA ? b : a;
                    hEntity centre = Point(round, 3);
                    if(centre == NONE) return Skip(c);
                    Constrain(T::PT_ON_LINE, centre, NONE, line);
                    return;
                }
                if(kA != GeoKind::LINE || kB != GeoKind::LINE) return Skip(c);
                if(twoPoints) {
                    hEntity pa = Point(c.first, c.firstPos), pb = Point(c.second, c.secondPos);
                    if(pa == NONE || pb == NONE) return Skip(c);
                    Constrain(T::POINTS_COINCIDENT, pa, pb);
                }
                Constrain(T::PERPENDICULAR, NONE, NONE, a, b);
                return;
            }
            case 5: {                                                 // tangent
                hEntity a = Edge(c.first, &kA), b = Edge(c.second, &kB);
                if(a == NONE || b == NONE) return Skip(c);
                if(!twoPoints) {
                    // Edge to edge: only line on line (collinear) is expressible.
                    if(c.firstPos == 0 && c.secondPos == 0 &&
                       kA == GeoKind::LINE && kB == GeoKind::LINE) {
                        Constrain(T::PARALLEL, NONE, NONE, a, b);
                        Constrain(T::PT_ON_LINE, Point(c.second, 1), NONE, a);
                        return;
                    }
                    return Skip(c);
                }
                // End to end: they meet there, and are tangent.
                hEntity pa = Point(c.first, c.firstPos), pb = Point(c.second, c.secondPos);
                if(pa == NONE || pb == NONE) return Skip(c);
                bool curveA = (kA == GeoKind::ARC), curveB = (kB == GeoKind::ARC);
                if(kA == GeoKind::LINE && kB == GeoKind::LINE) {
                    Constrain(T::POINTS_COINCIDENT, pa, pb);
                    Constrain(T::PARALLEL, NONE, NONE, a, b);
                } else if(curveA && kB == GeoKind::LINE) {
                    Constrain(T::POINTS_COINCIDENT, pa, pb);
                    Constrain(T::ARC_LINE_TANGENT, NONE, NONE, a, b,
                              IsFinish(c.first, c.firstPos));
                } else if(kA == GeoKind::LINE && curveB) {
                    Constrain(T::POINTS_COINCIDENT, pa, pb);
                    Constrain(T::ARC_LINE_TANGENT, NONE, NONE, b, a,
                              IsFinish(c.second, c.secondPos));
                } else if(curveA && curveB) {
                    Constrain(T::POINTS_COINCIDENT, pa, pb);
                    Constrain(T::CURVE_CURVE_TANGENT, NONE, NONE, a, b,
                              IsFinish(c.first, c.firstPos), IsFinish(c.second, c.secondPos));
                } else {
                    return Skip(c);
                }
                return;
            }
            case 6: {                                                 // distance
                if(c.second == GEO_UNDEF) {
                    hEntity line = Edge(c.first, &kA);
                    if(line == NONE || kA != GeoKind::LINE) return Skip(c);
                    Dimension(Constrain(T::PT_PT_DISTANCE, Point(c.first, 1), Point(c.first, 2)),
                              c, c.value);
                } else if(twoPoints) {
                    hEntity a = Point(c.first, c.firstPos), b = Point(c.second, c.secondPos);
                    if(a == NONE || b == NONE) return Skip(c);
                    Dimension(Constrain(T::PT_PT_DISTANCE, a, b), c, c.value);
                } else if(c.firstPos != 0 && c.secondPos == 0) {
                    hEntity p = Point(c.first, c.firstPos), line = Edge(c.second, &kB);
                    if(p == NONE || line == NONE || kB != GeoKind::LINE) return Skip(c);
                    Dimension(Constrain(T::PT_LINE_DISTANCE, p, NONE, line), c, c.value);
                } else {
                    return Skip(c);
                }
                return;
            }
            case 7: case 8: {                                         // horizontal/vertical distance
                hEntity axis = AxisLine(/*vertical=*/c.type == 8).entity(0);
                hEntity a, b;
                if(c.second == GEO_UNDEF && c.firstPos == 0) {        // a line's extent
                    if(Edge(c.first, &kA) == NONE || kA != GeoKind::LINE) return Skip(c);
                    a = Point(c.first, 1); b = Point(c.first, 2);
                } else if(c.second == GEO_UNDEF) {                    // a point from the origin
                    a = Point(-1, 1); b = Point(c.first, c.firstPos);
                } else {
                    a = Point(c.first, c.firstPos); b = Point(c.second, c.secondPos);
                }
                if(a == NONE || b == NONE) return Skip(c);
                Dimension(Constrain(T::PROJ_PT_DISTANCE, a, b, axis), c, c.value);
                return;
            }
            case 9: {                                                 // angle
                hEntity a, b;
                if(c.second == GEO_UNDEF) {                           // a line to the H axis
                    a = AxisLine(/*vertical=*/false).entity(0);
                    b = Edge(c.first, &kB);
                    kA = GeoKind::LINE;
                } else {
                    a = Edge(c.first, &kA);
                    b = Edge(c.second, &kB);
                }
                if(a == NONE || b == NONE || kA != GeoKind::LINE || kB != GeoKind::LINE)
                    return Skip(c);
                Dimension(Constrain(T::ANGLE, NONE, NONE, a, b), c, c.value, /*isAngle=*/true);
                return;
            }
            case 11: case 18: {                                       // radius, diameter
                hEntity e = Edge(c.first, &kA);
                if(e == NONE || (kA != GeoKind::CIRCLE && kA != GeoKind::ARC)) return Skip(c);
                hConstraint hc = Constrain(T::DIAMETER, NONE, NONE, e);
                if(c.type == 11) SK.GetConstraint(hc)->other = true;   // shown as a radius
                Dimension(hc, c, c.type == 11 ? 2.0 * c.value : c.value);
                return;
            }
            case 12: {                                                // equal
                hEntity a = Edge(c.first, &kA), b = Edge(c.second, &kB);
                if(a == NONE || b == NONE) return Skip(c);
                bool roundA = (kA == GeoKind::CIRCLE || kA == GeoKind::ARC);
                bool roundB = (kB == GeoKind::CIRCLE || kB == GeoKind::ARC);
                if(kA == GeoKind::LINE && kB == GeoKind::LINE) {
                    Constrain(T::EQUAL_LENGTH_LINES, NONE, NONE, a, b);
                } else if(roundA && roundB) {
                    Constrain(T::EQUAL_RADIUS, NONE, NONE, a, b);
                } else {
                    return Skip(c);
                }
                return;
            }
            case 13: {                                                // point on object
                hEntity p = Point(c.first, c.firstPos), e = Edge(c.second, &kB);
                if(p == NONE || e == NONE) return Skip(c);
                if(kB == GeoKind::LINE) {
                    Constrain(T::PT_ON_LINE, p, NONE, e);
                } else if(kB == GeoKind::CIRCLE || kB == GeoKind::ARC) {
                    Constrain(T::PT_ON_CIRCLE, p, NONE, e);
                } else {
                    return Skip(c);
                }
                return;
            }
            case 14: {                                                // symmetric
                hEntity a = Point(c.first, c.firstPos), b = Point(c.second, c.secondPos);
                if(a == NONE || b == NONE) return Skip(c);
                if(c.thirdPos == 0) {                                 // about a line
                    GeoKind kC = GeoKind::NONE;
                    hEntity line = Edge(c.third, &kC);
                    if(line == NONE || kC != GeoKind::LINE) return Skip(c);
                    Constrain(T::SYMMETRIC_LINE, a, b, line);
                } else {                                              // about a point
                    hEntity mid = Point(c.third, c.thirdPos);
                    if(mid == NONE) return Skip(c);
                    // A construction line from one point to the other, with the
                    // third point at its middle.
                    hRequest hr = SS.GW.AddRequest(Request::Type::LINE_SEGMENT,
                                                   /*rememberForUndo=*/false);
                    SK.GetEntity(hr.entity(1))->PointForceTo(SK.GetEntity(a)->PointGetNum());
                    SK.GetEntity(hr.entity(2))->PointForceTo(SK.GetEntity(b)->PointGetNum());
                    SK.GetRequest(hr)->construction = true;
                    Constraint::Constrain(T::POINTS_COINCIDENT, hr.entity(1), a, NONE);
                    Constraint::Constrain(T::POINTS_COINCIDENT, hr.entity(2), b, NONE);
                    Constrain(T::AT_MIDPOINT, mid, NONE, hr.entity(0));
                }
                return;
            }
            default:
                return Skip(c);
        }
    }

    void Run() {
        wrkpl = SS.GW.ActiveWorkplane();
        Entity *w = SK.GetEntity(wrkpl);
        Entity *n = SK.GetEntity(w->normal);
        origin = w->WorkplaneGetOffset();
        u = n->NormalU();
        v = n->NormalV();
        normal = n->NormalGetNum();

        for(const FcGeo &g : sk.geometry) made.push_back(MakeGeometry(g));
        // External geometry (edges taken from other objects) is fixed in
        // FreeCAD; here it's construction geometry, held where it is. The
        // first two entries are the sketch's own axes.
        for(size_t i = 0; i < sk.external.size(); i++) {
            Made m;
            if(i >= 2) {
                FcGeo g = sk.external[i];
                g.construction = true;
                m = MakeGeometry(g);
                if(m.kind != GeoKind::NONE) {
                    int points = (m.kind == GeoKind::LINE) ? 2 : (m.kind == GeoKind::ARC) ? 3 : 1;
                    for(int p = 0; p < points; p++) {
                        hEntity pe = (m.kind == GeoKind::POINT) ? m.hr.entity(0)
                                                                 : m.hr.entity(p + 1);
                        Constraint::Constrain(Constraint::Type::WHERE_DRAGGED, pe,
                                              Entity::NO_ENTITY, Entity::NO_ENTITY);
                    }
                    if(m.kind == GeoKind::CIRCLE) {
                        hConstraint hc = Constraint::Constrain(Constraint::Type::DIAMETER,
                            Entity::NO_ENTITY, Entity::NO_ENTITY, m.hr.entity(0));
                        SK.GetConstraint(hc)->ModifyToSatisfy(&SK);
                    }
                }
            }
            madeExternal.push_back(m);
        }
        for(const FcConstraint &c : sk.constraints) {
            if(!c.active) { inactive++; continue; }
            unsigned before = skipped;
            MakeConstraint(c);
            if(skipped == before) carried++;
        }
    }
};

//-----------------------------------------------------------------------------
// Rebuilding a FreeCAD PartDesign part: each feature's sketch in a workplane
// at the sketch's placement, then an extrusion or a revolve, as FreeCAD did.
//-----------------------------------------------------------------------------
class FcModel;
static FcModel *buildingModel = NULL;
static void FlushPendingRun();

hGroup AddGroupAfterActive(Group g) {
    // Features from FreeCAD's shapes that were waiting go in first.
    FlushPendingRun();
    bool afterActive = false;
    for(hGroup hg : SK.groupOrder) {
        Group *gi = SK.GetGroup(hg);
        if(afterActive) gi->order += 1;
        if(gi->h == SS.GW.activeGroup) {
            g.order = gi->order + 1;
            afterActive = true;
        }
    }
    SK.group.AddAndAssignId(&g);
    Group *gg = SK.GetGroup(g.h);
    gg->clean = false;
    SS.GW.activeGroup = gg->h;
    // This first generation only makes the group's parameters, which still
    // hold SolveSpace's defaults (an extrusion of no length, a pattern of
    // 30 degree steps whose last copy lands on its first): a Boolean that
    // fails with those says nothing about the real feature, and mustn't
    // leave the group made of triangles (see groupmesh.cpp).
    fcstdGroupSettingUp = true;
    SS.GenerateAll(SolveSpaceUI::Generate::UNTIL_ACTIVE);
    fcstdGroupSettingUp = false;
    gg = SK.GetGroup(g.h);
    if(gg->type == Group::Type::DRAWING_WORKPLANE) {
        gg->activeWorkplane = gg->h.entity(0);
    }
    return gg->h;
}

Group NewGroup(Group::Type type, const std::string &name) {
    Group g = {};
    g.visible = true;
    g.color = RGBi(100, 100, 100);
    g.scale = 1;
    g.type = type;
    g.name = name;
    return g;
}

struct FcModelReport {
    unsigned sketches = 0, extrusions = 0, revolves = 0, patterns = 0, mirrors = 0;
    unsigned constraintsCarried = 0, constraintsTotal = 0;
    unsigned meshGroups = 0;                           // fell back to triangle meshes
    std::map<std::string, unsigned> fromFreeCad;       // features put in from FreeCAD's shapes
    unsigned freeCadRuns = 0;
    unsigned basesFromFreeCad = 0;                     // features built on FreeCAD's shape of their base
    std::string finishedFromFreeCad;                   // the finished part, from FreeCAD
    unsigned separateParts = 0;
    std::vector<std::string> otherBodies;      // Bodies put alongside the last one
    unsigned hiddenBodyFeatures = 0;            // features of Bodies hidden in FreeCAD
    std::vector<std::string> meshFallbacksReplaced;    // went on from FreeCAD's shape after these
    std::vector<std::string> approximated;            // done, but not exactly as FreeCAD
    std::map<std::string, unsigned> notRebuilt;        // feature kinds left out
};

class FcModel {
public:
    const std::vector<FcSketch> &sketches;
    const std::vector<FcObject> &objects;
    FcModelReport report;
    FcPlacement body;               // the body's own placement
    double throughLength = 1000;    // for "through all" and "up to" features

    FcModel(const std::vector<FcSketch> &s, const std::vector<FcObject> &o)
        : sketches(s), objects(o) {}

    const FcSketch *SketchNamed(const std::string &name) {
        for(const FcSketch &s : sketches) if(s.name == name) return &s;
        return NULL;
    }

    // A sketch's placement in the model (the body's placement applied).
    FcPlacement Global(const FcSketch &s) {
        FcPlacement p;
        p.q   = body.q.Times(s.placement.q).WithMagnitude(1);
        p.pos = body.pos.Plus(body.q.Rotate(s.placement.pos));
        return p;
    }

    // A fixed point, in a 3D group, at each placement used.
    hGroup placementsGroup = {};
    std::map<std::string, hEntity> origins;

    hEntity OriginFor(const FcSketch &s) {
        auto it = origins.find(s.name);
        if(it != origins.end()) return it->second;
        hGroup was = SS.GW.activeGroup;
        SS.GW.activeGroup = placementsGroup;
        hRequest hr = SS.GW.AddRequest(Request::Type::DATUM_POINT, /*rememberForUndo=*/false);
        SK.GetEntity(hr.entity(0))->PointForceTo(Global(s).pos);
        Constraint::Constrain(Constraint::Type::WHERE_DRAGGED, hr.entity(0),
                              Entity::NO_ENTITY, Entity::NO_ENTITY);
        SS.GW.activeGroup = was;
        origins[s.name] = hr.entity(0);
        return hr.entity(0);
    }

    // A fixed point and a fixed line through it, in the placements group,
    // for an axis that isn't in a sketch.
    void AxisEntities(Vector base, Vector dir, hEntity *point, hEntity *line) {
        hGroup was = SS.GW.activeGroup;
        SS.GW.activeGroup = placementsGroup;
        hRequest hr = SS.GW.AddRequest(Request::Type::LINE_SEGMENT, /*rememberForUndo=*/false);
        SK.GetRequest(hr)->construction = true;
        SK.GetEntity(hr.entity(1))->PointForceTo(base);
        SK.GetEntity(hr.entity(2))->PointForceTo(base.Plus(dir.WithMagnitude(10)));
        Constraint::Constrain(Constraint::Type::WHERE_DRAGGED, hr.entity(1),
                              Entity::NO_ENTITY, Entity::NO_ENTITY);
        Constraint::Constrain(Constraint::Type::WHERE_DRAGGED, hr.entity(2),
                              Entity::NO_ENTITY, Entity::NO_ENTITY);
        SS.GW.activeGroup = was;
        *point = hr.entity(1);
        *line  = hr.entity(0);
    }

    // The sketch, in a new workplane group; returns the group, and the
    // importer (for its entities).
    hGroup SketchGroup(const FcSketch &s, std::unique_ptr<FcImporter> *imp) {
        hEntity origin = OriginFor(s);
        SS.GenerateAll(SolveSpaceUI::Generate::UNTIL_ACTIVE);
        Group g = NewGroup(Group::Type::DRAWING_WORKPLANE, s.label);
        // FreeCAD's sketches often hold a constraint more than they need,
        // which FreeCAD doesn't mind.
        g.allowRedundant = true;
        g.subtype = Group::Subtype::WORKPLANE_BY_POINT_ORTHO;
        g.predef.q = Global(s).q;
        g.predef.origin = origin;
        hGroup hg = AddGroupAfterActive(g);
        imp->reset(new FcImporter(s));
        (*imp)->Run();
        report.sketches++;
        report.constraintsCarried += (*imp)->carried;
        report.constraintsTotal += (unsigned)s.constraints.size();
        SS.GenerateAll(SolveSpaceUI::Generate::UNTIL_ACTIVE);
        return hg;
    }

    // Some point of the sketch, for the extrusion's length.
    hEntity AnyPoint(FcImporter &imp) {
        for(size_t i = 0; i < imp.made.size(); i++) {
            hEntity p = imp.Point((int)i, imp.made[i].kind == GeoKind::CIRCLE ? 3 : 1);
            if(p != Entity::NO_ENTITY) return p;
        }
        return Entity::NO_ENTITY;
    }

    // A reflection in a plane, for FreeCAD's Mirrored.
    struct Mirror {
        Vector p, m;            // a point on the plane, and its unit normal
        Vector Point(Vector x) const { return x.Minus(m.ScaledBy(2 * x.Minus(p).Dot(m))); }
        Vector Dir(Vector d) const   { return d.Minus(m.ScaledBy(2 * d.Dot(m))); }
    };
    std::deque<FcSketch> mirroredSketches;

    // The sketch reflected: the same geometry with y negated, in a frame
    // (Ru, -Rv) whose normal is Rn, so it lies where the reflection puts it.
    const FcSketch *MirrorSketch(const FcSketch &s, const Mirror &mir) {
        FcSketch r = s;
        r.label = s.label + "-mirrored";
        r.name  = s.name + "-mirrored" + std::to_string(mirroredSketches.size());
        for(FcGeo &g : r.geometry) {
            g.y0 = -g.y0; g.y1 = -g.y1; g.cy = -g.cy;
            if(g.kind == GeoKind::ARC || g.kind == GeoKind::CIRCLE) g.reversed = !g.reversed;
        }
        for(FcGeo &g : r.external) {
            g.y0 = -g.y0; g.y1 = -g.y1; g.cy = -g.cy;
            if(g.kind == GeoKind::ARC || g.kind == GeoKind::CIRCLE) g.reversed = !g.reversed;
        }
        for(FcConstraint &c : r.constraints) {
            if(c.type == 8) c.value = -c.value;              // DistanceY
        }
        FcPlacement gp = Global(s);
        Vector u = mir.Dir(gp.q.RotationU()), v = mir.Dir(gp.q.RotationV()).ScaledBy(-1);
        Quaternion q = Quaternion::From(u, v);
        Vector pos = mir.Point(gp.pos);
        // Back into the body's frame, since Global() applies it.
        Quaternion bi = body.q.Inverse();
        r.placement.q   = bi.Times(q).WithMagnitude(1);
        r.placement.pos = bi.Rotate(pos.Minus(body.pos));
        mirroredSketches.push_back(r);
        return &mirroredSketches.back();
    }

    bool ResolvePlane(const FcObject &f, const char *prop, Mirror *mir) {
        std::string target = f.Link(prop), sub = f.Sub(prop);
        const FcObject *o = ObjectNamed(target);
        if(o == NULL) return false;
        if(o->type == "App::Plane") {
            std::string role = o->Link("Role");
            if(role.empty()) role = o->name;
            Vector n;
            if(role.compare(0, 8, "XY_Plane") == 0)      n = Vector::From(0, 0, 1);
            else if(role.compare(0, 8, "XZ_Plane") == 0) n = Vector::From(0, 1, 0);
            else if(role.compare(0, 8, "YZ_Plane") == 0) n = Vector::From(1, 0, 0);
            else return false;
            mir->p = body.pos;
            mir->m = body.q.Rotate(n);
            return true;
        }
        if(const FcSketch *sk = SketchNamed(target)) {
            FcPlacement gp = Global(*sk);
            mir->p = gp.pos;
            // A sketch axis: the plane through it, square to the sketch.
            if(sub == "V_Axis")      mir->m = gp.q.RotationU();
            else if(sub == "H_Axis") mir->m = gp.q.RotationV();
            else                     mir->m = gp.q.RotationN();
            return true;
        }
        if(o->type == "PartDesign::Plane") {
            if(const Tag *t = o->Prop("Placement")) {
                FcPlacement pl = PlacementFrom(*t);
                mir->p = body.pos.Plus(body.q.Rotate(pl.pos));
                mir->m = body.q.Rotate(pl.q.RotationN());
                return true;
            }
        }
        return false;
    }

    void Mirrored(const FcObject &f) {
        Mirror mir;
        if(!ResolvePlane(f, "MirrorPlane", &mir) || mir.m.Magnitude() < 1e-9) {
            NotBuilt("Mirrored (plane not understood)");
            return;
        }
        mir.m = mir.m.WithMagnitude(1);
        for(const std::string &name : f.Links("Originals")) {
            const FcObject *o = ObjectNamed(name);
            std::string t = o ? o->type : "";
            if(t != "PartDesign::Pad" && t != "PartDesign::AdditiveExtrude" &&
               t != "PartDesign::Pocket" && t != "PartDesign::Revolution" &&
               t != "PartDesign::Groove") {
                NotBuilt("Mirrored (of a " + (t.size() > 12 ? t.substr(12) : t) + ")");
                return;
            }
        }
        for(const std::string &name : f.Links("Originals")) {
            const FcObject *o = ObjectNamed(name);
            if(o == NULL) continue;
            const std::string &t = o->type;
            if(t == "PartDesign::Pad" || t == "PartDesign::AdditiveExtrude") Extrusion(*o, false, &mir);
            else if(t == "PartDesign::Pocket")                         Extrusion(*o, true, &mir);
            else if(t == "PartDesign::Revolution")                     Revolve(*o, false, &mir);
            else if(t == "PartDesign::Groove")                         Revolve(*o, true, &mir);
            else { NotBuilt("Mirrored (of a " + t.substr(12) + ")"); continue; }
            Group *g = SK.GetGroup(SS.GW.activeGroup);
            g->name = f.label + "-" + o->label;
        }
        report.mirrors++;
    }

    void ExtrusionGroup(const std::string &name, hGroup sketchGroup, hEntity wrkpl,
                        FcImporter &imp, Vector dir, double length, bool midplane, bool cut) {
        Group g = NewGroup(Group::Type::EXTRUDE, name);
        g.opA = sketchGroup;
        g.predef.entityB = wrkpl;
        g.subtype = midplane ? Group::Subtype::TWO_SIDED : Group::Subtype::ONE_SIDED;
        g.meshCombine = Combine(cut);
        hGroup hg = AddGroupAfterActive(g);
        Group *gg = SK.GetGroup(hg);
        gg->ExtrusionForceVectorTo(dir.WithMagnitude(midplane ? length / 2 : length));
        SS.GenerateAll(SolveSpaceUI::Generate::UNTIL_ACTIVE);

        // The length, as a dimension that can be edited.
        hEntity p = AnyPoint(imp);
        if(p != Entity::NO_ENTITY) {
            gg = SK.GetGroup(hg);
            gg->activeWorkplane = Entity::FREE_IN_3D;
            hConstraint hc = Constraint::Constrain(Constraint::Type::PT_PT_DISTANCE,
                gg->Remap(p, Group::REMAP_BOTTOM), gg->Remap(p, Group::REMAP_TOP),
                Entity::NO_ENTITY);
            SK.GetConstraint(hc)->valA = length;
        }
        SS.GenerateAll(SolveSpaceUI::Generate::UNTIL_ACTIVE);
    }

    void Extrusion(const FcObject &f, bool pocket, const Mirror *mir = NULL) {
        const FcSketch *s = SketchNamed(f.Link("Profile").empty() ? f.Link("Sketch")
                                                                  : f.Link("Profile"));
        if(s == NULL) { NotBuilt(NoSketchWhy(f)); return; }
        if(mir) s = MirrorSketch(*s, *mir);
        std::unique_ptr<FcImporter> imp;
        hGroup sketchGroup = SketchGroup(*s, &imp);
        hEntity wrkpl = SK.GetGroup(sketchGroup)->h.entity(0);

        Vector n = Global(*s).q.RotationN();
        Vector dir = pocket ? n.ScaledBy(-1) : n;
        if(f.Bool("Reversed")) dir = dir.ScaledBy(-1);
        double length = f.Num("Length", 10);
        int type = (int)f.Num("Type", 0);
        // FreeCAD 1.1 on: SideType 0 one side, 1 two sides, 2 symmetric.
        int sideType = (int)f.Num("SideType", 0);
        bool midplane = f.Bool("Midplane") || sideType == 2;
        if(sideType == 1 && type == 0) type = 4;
        if(type == 3 || type == 5) {
            // Up to a face (or a shape): how far depends on that face, which
            // may be anywhere, so going through everything can cut far too
            // much. FreeCAD's shape of it is used instead.
            NotBuilt(f.type.substr(12) + " (up to a face)");
            return;
        }
        if(type == 1 || type == 2) {
            // Through all, up to first, up to face: as far as the model goes.
            length = throughLength;
            report.approximated.push_back(f.label + ": \"up to\"/\"through all\" made as " +
                                          SS.MmToString(length) + " long");
        }
        double length2 = 0;
        if(type == 4) length2 = f.Num("Length2", 0);
        if(f.Bool("UseCustomVector")) {
            report.approximated.push_back(f.label + ": custom direction made along the sketch's normal");
        }

        ExtrusionGroup(f.label, sketchGroup, wrkpl, *imp, dir, length, midplane, pocket);
        if(length2 > 0) {
            // FreeCAD's second length goes the other way from the sketch.
            ExtrusionGroup(f.label + "-2", sketchGroup, wrkpl, *imp, dir.ScaledBy(-1), length2,
                           false, pocket);
        }
        report.extrusions++;
    }

    void Revolve(const FcObject &f, bool groove, const Mirror *mir = NULL) {
        const FcSketch *s = SketchNamed(f.Link("Profile").empty() ? f.Link("Sketch")
                                                                  : f.Link("Profile"));
        if(s == NULL) { NotBuilt(NoSketchWhy(f)); return; }
        if(mir) s = MirrorSketch(*s, *mir);
        FcPlacement place = Global(*s);
        Vector u = place.q.RotationU(), v = place.q.RotationV(), n = place.q.RotationN();

        // The axis: FreeCAD keeps it resolved (Base and Axis, in the body's
        // coordinates); older files name a sketch axis.
        Vector base, axis;
        if(f.VectorOf("Base", &base) && f.VectorOf("Axis", &axis)) {
            base = body.pos.Plus(body.q.Rotate(base));
            axis = body.q.Rotate(axis);
            if(mir) {
                // A reflection turns the other way round its axis.
                base = mir->Point(base);
                axis = mir->Dir(axis).ScaledBy(-1);
            }
        } else {
            const Tag *ra = f.Prop("ReferenceAxis");
            std::string sub = ra ? ra->Get("value") : "";
            base = place.pos;
            axis = v;                                   // the sketch's V axis by default
            if(ra && f.Link("ReferenceAxis") == s->name) {
                // A LinkSub's sub-element isn't kept by the scanner; V is FreeCAD's default.
            }
        }
        if(axis.Magnitude() < 1e-9 || fabs(axis.WithMagnitude(1).Dot(n)) > 1e-6) {
            NotBuilt(f.label + " (axis not in the sketch's plane)");
            return;
        }
        axis = axis.WithMagnitude(1);
        if(f.Bool("Reversed")) axis = axis.ScaledBy(-1);
        std::unique_ptr<FcImporter> imp;
        hGroup sketchGroup = SketchGroup(*s, &imp);

        // A fixed construction line along the axis, in the sketch.
        Vector b2 = base.Minus(place.pos);
        double bu = b2.Dot(u), bv = b2.Dot(v), au = axis.Dot(u), av = axis.Dot(v);
        SS.GW.activeGroup = sketchGroup;
        hRequest hr = SS.GW.AddRequest(Request::Type::LINE_SEGMENT, /*rememberForUndo=*/false);
        SK.GetEntity(hr.entity(1))->PointForceTo(imp->At(bu, bv));
        SK.GetEntity(hr.entity(2))->PointForceTo(imp->At(bu + 10 * au, bv + 10 * av));
        SK.GetRequest(hr)->construction = true;
        Constraint::Constrain(Constraint::Type::WHERE_DRAGGED, hr.entity(1),
                              Entity::NO_ENTITY, Entity::NO_ENTITY);
        Constraint::Constrain(Constraint::Type::WHERE_DRAGGED, hr.entity(2),
                              Entity::NO_ENTITY, Entity::NO_ENTITY);
        SS.GenerateAll(SolveSpaceUI::Generate::UNTIL_ACTIVE);

        double angle = f.Num("Angle", 360);
        int sideType = (int)f.Num("SideType", 0);
        if(sideType == 1) {
            report.approximated.push_back(f.label + ": two angles made as one of " +
                                          ssprintf("%g", angle + f.Num("Angle2", 0)));
            angle += f.Num("Angle2", 0);
        }
        bool midplane = f.Bool("Midplane") || sideType == 2;
        bool full = fabs(angle - 360) < 1e-6 || angle > 360;
        Group g = NewGroup(full ? Group::Type::LATHE : Group::Type::REVOLVE, f.label);
        g.opA = sketchGroup;
        g.predef.origin = hr.entity(1);
        g.predef.entityB = hr.entity(0);
        g.meshCombine = Combine(groove);
        if(!full) {
            g.valA = 2;
            g.subtype = midplane ? Group::Subtype::TWO_SIDED : Group::Subtype::ONE_SIDED;
        }
        hGroup hg = AddGroupAfterActive(g);
        if(!full) {
            Param *pa = SK.param.FindByIdNoOops(SK.GetGroup(hg)->h.param(3));
            double rad = angle * PI / 180.0;
            if(pa) pa->val = midplane ? rad / 2 : rad;
            SS.GenerateAll(SolveSpaceUI::Generate::UNTIL_ACTIVE);
        }
        report.revolves++;
    }

    // The solid group each feature ended in, and the last solid group made.
    std::map<std::string, hGroup> featureGroup;
    hGroup lastSolid = {};

    // Why a feature's profile couldn't be used: often it isn't a sketch at
    // all (a scripted 2D object, like the sprocket and gear generators).
    std::string NoSketchWhy(const FcObject &f) {
        std::string prof = f.Link("Profile").empty() ? f.Link("Sketch") : f.Link("Profile");
        const FcObject *po = prof.empty() ? NULL : ObjectNamed(prof);
        if(po && po->type.find("Sketcher::") == std::string::npos) {
            return f.type.substr(12) + " (its profile is a " + po->type + ", not a sketch)";
        }
        return f.type.substr(12) + " (no sketch)";
    }

    const FcObject *ObjectNamed(const std::string &name) {
        for(const FcObject &o : objects) if(o.name == name) return &o;
        return NULL;
    }

    // A line for a pattern: an origin axis, or a sketch's axes.
    bool ResolveLine(const FcObject &f, const char *prop, Vector *base, Vector *dir) {
        std::string target = f.Link(prop), sub = f.Sub(prop);
        const FcObject *o = ObjectNamed(target);
        if(o == NULL) return false;
        if(o->type == "App::Line") {
            std::string role = o->Link("Role");
            if(role.empty()) role = o->name;
            Vector d;
            if(role.compare(0, 6, "X_Axis") == 0)      d = Vector::From(1, 0, 0);
            else if(role.compare(0, 6, "Y_Axis") == 0) d = Vector::From(0, 1, 0);
            else if(role.compare(0, 6, "Z_Axis") == 0) d = Vector::From(0, 0, 1);
            else return false;
            *base = body.pos;
            *dir  = body.q.Rotate(d);
            return true;
        }
        if(const FcSketch *s = SketchNamed(target)) {
            FcPlacement p = Global(*s);
            *base = p.pos;
            if(sub == "H_Axis")      *dir = p.q.RotationU();
            else if(sub == "V_Axis") *dir = p.q.RotationV();
            else if(sub == "N_Axis" || sub.empty()) *dir = p.q.RotationN();
            else return false;
            return true;
        }
        return false;
    }

    void Pattern(const FcObject &f, bool polar) {
        std::vector<std::string> originals = f.Links("Originals");
        if(originals.size() != 1) {
            NotBuilt(f.type.substr(12) + " (of more than one feature)");
            return;
        }
        auto it = featureGroup.find(originals[0]);
        if(it == featureGroup.end()) {
            NotBuilt(f.type.substr(12) + " (of a feature that wasn't built here)");
            return;
        }
        if(it->second != lastSolid) {
            // SolveSpace repeats a group against the solid before it, so the
            // feature repeated must be the one just built.
            NotBuilt(f.type.substr(12) + " (not of the feature just before)");
            return;
        }
        Vector base, dir;
        if(!ResolveLine(f, polar ? "Axis" : "Direction", &base, &dir) || dir.Magnitude() < 1e-9) {
            NotBuilt(f.type.substr(12) + " (axis not understood)");
            return;
        }
        dir = dir.WithMagnitude(1);
        if(f.Bool("Reversed")) dir = dir.ScaledBy(-1);
        int n = (int)f.Num("Occurrences", 2);
        if(n < 2) return;

        Group g = NewGroup(polar ? Group::Type::ROTATE : Group::Type::TRANSLATE, f.label);
        g.opA = it->second;
        if(polar) {
            AxisEntities(base, dir, &g.predef.origin, &g.predef.entityB);
        } else {
            g.predef.entityB = Entity::FREE_IN_3D;
        }
        g.valA = n;
        g.subtype = Group::Subtype::ONE_SIDED;
        g.skipFirst = false;
        hGroup hg = AddGroupAfterActive(g);
        Group *gg = SK.GetGroup(hg);
        auto set = [&](int i, double v) {
            Param *pa = SK.param.FindByIdNoOops(gg->h.param(i));
            if(pa) pa->val = v;
        };
        if(polar) {
            double angle = f.Num("Angle", 360) * PI / 180;
            double step = (fabs(angle - 2 * PI) < 1e-9) ? angle / n : angle / (n - 1);
            set(0, base.x); set(1, base.y); set(2, base.z);
            // SolveSpace turns copy a by 4 * a * param 3 (see GenerateForStepAndRepeat).
            set(3, step / 4);
            set(4, dir.x); set(5, dir.y); set(6, dir.z);
        } else {
            double length = f.Num("Length", 10);
            Vector step = dir.ScaledBy(length / (n - 1) / 2);   // copy a moves by 2 * a * step
            set(0, step.x); set(1, step.y); set(2, step.z);
        }
        SS.GenerateAll(SolveSpaceUI::Generate::UNTIL_ACTIVE);
        featureGroup[f.name] = hg;
        lastSolid = hg;
        report.patterns++;
    }

    // Set when a feature can't be built here, with why: it then comes from
    // FreeCAD's shapes (see FlushRun).
    bool featureFailed = false;
    std::string failedWhy;
    void NotBuilt(const std::string &why) {
        featureFailed = true;
        if(failedWhy.empty()) failedWhy = why;
    }

    static bool IsSolidFeature(const std::string &t) {
        return t.compare(0, 12, "PartDesign::") == 0 && t != "PartDesign::Body" &&
               t != "PartDesign::Plane" && t != "PartDesign::Line" &&
               t != "PartDesign::Point" && t != "PartDesign::CoordinateSystem" &&
               t != "PartDesign::ShapeBinder" && t != "PartDesign::SubShapeBinder" &&
               t != "PartDesign::FeatureBase" && t.find("Datum") == std::string::npos;
    }

    // Features taken from FreeCAD's shapes: see FlushRun.
    const std::string *zip = NULL;
    Platform::Path partsDir;                // where those shapes are written
    std::string previousFeature;
    std::vector<const FcObject *> run;
    std::map<std::string, unsigned> runWhy;
    bool flushing = false;

    std::string ShapeFileOf(const std::string &name) {
        const FcObject *o = ObjectNamed(name);
        if(o == NULL) return "";
        const Tag *t = o->Prop("Shape");
        return t ? t->Get("file") : "";
    }

    static std::string SafeName(std::string n) {
        for(char &c : n) {
            if(!(isalnum((unsigned char)c) || c == '-' || c == '_' || (unsigned char)c >= 0x80)) c = '-';
        }
        return n;
    }

    bool WriteMember(const std::string &member, const Platform::Path &to) {
        std::string data;
        if(zip == NULL || !ZipMember(*zip, member, &data)) return false;
        return WriteFile(to, data);
    }

    // Several Bodies in one file (an App::Part of them, say): FreeCAD shows
    // each as its own solid. SolveSpace has one solid so far, so each
    // Body's features are built on their own, the first of them starting
    // the solid again (REPLACE), and at the end FreeCAD's shapes of the
    // Bodies before the last are put alongside it (ASSEMBLE).
    std::map<std::string, std::string> bodyOf;
    std::string currentBody;
    std::vector<std::string> bodiesDone;
    bool restartSolid = false;
    Group::CombineAs Combine(bool cut) {
        if(restartSolid && !cut) {
            restartSolid = false;
            return Group::CombineAs::REPLACE;
        }
        return cut ? Group::CombineAs::DIFFERENCE : Group::CombineAs::UNION;
    }

    void LinkShape(const Platform::Path &file, const std::string &name,
                   Group::CombineAs how = Group::CombineAs::REPLACE) {
        Group g = NewGroup(Group::Type::LINKED, name);
        g.linkFile = file;
        g.meshCombine = how;
        flushing = true;
        hGroup hg = AddGroupAfterActive(g);
        flushing = false;
        SS.ReloadAllLinked(SS.saveFile);
        Group *gg = SK.GetGroup(hg);
        // FreeCAD's shapes are where they belong: no move, no turn.
        double at[7] = { 0, 0, 0, 1, 0, 0, 0 };
        for(int i = 0; i < 7; i++) {
            Param *pa = SK.param.FindByIdNoOops(gg->h.param(i));
            if(pa) pa->val = at[i];
        }
        SS.GenerateAll(SolveSpaceUI::Generate::UNTIL_ACTIVE);
        lastSolid = hg;
    }

    // The run of features SolveSpace couldn't build goes in as FreeCAD's own
    // shape after the last of them, which replaces the solid so far: the
    // features after it (pockets and so on) are built on it as usual.
    void FlushRun() {
        if(run.empty() || flushing) return;
        std::vector<const FcObject *> r = run;
        std::map<std::string, unsigned> why = runWhy;
        run.clear();
        runWhy.clear();
        auto leaveOut = [&](const std::string &reason) {
            for(auto &w : why) report.notRebuilt[w.first + reason] += w.second;
        };

        std::string after = ShapeFileOf(r.back()->name);
        if(after.empty()) {
            leaveOut(" (FreeCAD's shape isn't in the file)");
            return;
        }
        std::string name = SafeName(r.front()->label);
        if(r.size() > 1) name += "-" + SafeName(r.back()->label);

        mkdir(partsDir.raw.c_str(), 0777);
        Platform::Path shape = partsDir.Join(name + ".brp");
        if(!WriteMember(after, shape)) {
            leaveOut(" (its shape couldn't be written to " + partsDir.raw + ")");
            return;
        }
        LinkShape(shape, name);
        // (Not as built features: a pattern of one of them can't repeat a
        // group, so it comes from FreeCAD's shapes too.)
        for(const FcObject *o : r) featureGroup.erase(o->name);
        for(auto &w : why) report.fromFreeCad[w.first] += w.second;
        report.freeCadRuns++;
    }

    // What FreeCAD built a feature on: its BaseFeature (FreeCAD 0.17 on), or
    // else the solid its sketch is on (older files, where that can be a
    // Part workbench object), or else the feature before it.
    std::string BaseOf(const FcObject &f) {
        if(f.Prop("BaseFeature")) return f.Link("BaseFeature");
        std::string sk = f.Link("Profile").empty() ? f.Link("Sketch") : f.Link("Profile");
        if(const FcObject *so = ObjectNamed(sk)) {
            std::string sup = so->Link("Support");
            if(sup.empty()) sup = so->Link("AttachmentSupport");
            const FcObject *base = ObjectNamed(sup);
            if(base && base->Prop("Shape") && !ShapeFileOf(sup).empty() &&
               base->type.find("Sketch") == std::string::npos &&
               base->type != "App::Plane" && base->type != "PartDesign::Plane") {
                return sup;
            }
        }
        return previousFeature;
    }

    // If FreeCAD built this feature on something other than what's been
    // built here (a Part workbench fusion or chamfer in an old file, say),
    // the part becomes FreeCAD's shape of that first.
    void StartFrom(const FcObject &f) {
        const std::string &t = f.type;
        if(t == "PartDesign::PolarPattern" || t == "PartDesign::LinearPattern" ||
           t == "PartDesign::Mirrored" || t == "PartDesign::MultiTransform") {
            return;
        }
        std::string base = BaseOf(f);
        if(base.empty() || base == previousFeature) return;
        bool inRun = false;
        for(const FcObject *o : run) if(o->name == base) inRun = true;
        if(inRun) return;
        if(ShapeFileOf(base).empty()) return;
        FlushRun();
        const FcObject *bo = ObjectNamed(base);
        LinkFreeCadShape(base, (bo ? bo->label : base) + "-FreeCAD");
        previousFeature = base;
        report.basesFromFreeCad++;
    }

    bool LinkFreeCadShape(const std::string &object, const std::string &name,
                          Group::CombineAs how = Group::CombineAs::REPLACE) {
        std::string file = ShapeFileOf(object);
        if(file.empty()) return false;
        mkdir(partsDir.raw.c_str(), 0777);
        Platform::Path shape = partsDir.Join(SafeName(name) + ".brp");
        if(!WriteMember(file, shape)) return false;
        LinkShape(shape, SafeName(name), how);
        return true;
    }

    // What FreeCAD shows as the finished part: the object nothing else is
    // made from. If that isn't what the rebuild ended with (an old file can
    // finish with a Part workbench fusion), FreeCAD's shape of it ends it.
    // What's hidden in FreeCAD (older files keep that in GuiDocument.xml).
    std::set<std::string> HiddenObjects() {
        std::set<std::string> hidden;
        std::string gui;
        if(zip && ZipMember(*zip, "GuiDocument.xml", &gui)) {
            size_t at = 0;
            Tag t;
            std::string provider, property;
            while(NextTag(gui, &at, &t)) {
                if(t.name == "ViewProvider" && !t.closing) provider = t.Get("name");
                else if(t.name == "Property" && !t.closing) property = t.Get("name");
                else if(t.name == "Bool" && property == "Visibility" && t.Get("value") == "false") {
                    hidden.insert(provider);
                }
            }
        }
        for(const FcObject &o : objects) {
            if(o.Prop("Visibility") && !o.Bool("Visibility")) hidden.insert(o.name);
        }
        // What's inside a hidden container (an App::Part, a group) is hidden
        // too. (A Body's own Group lists its features, which FreeCAD hides
        // anyway; only containers of Bodies count here.)
        for(bool more = true; more; ) {
            more = false;
            for(const FcObject &o : objects) {
                if(!hidden.count(o.name) || o.type == "PartDesign::Body") continue;
                if(o.type.compare(0, 5, "App::") != 0) continue;
                for(const std::string &m : o.Links("Group")) {
                    const FcObject *mo = ObjectNamed(m);
                    if(mo && mo->type == "PartDesign::Body" && !hidden.count(m)) {
                        hidden.insert(m);
                        more = true;
                    }
                }
            }
        }
        return hidden;
    }

    void FinishedPart() {
        std::set<std::string> used;
        for(const FcObject &o : objects) {
            if(o.type == "PartDesign::Body") continue;        // (its Group lists everything)
            for(auto &p : o.props) {
                if(p.first == "Group" || p.first == "OriginFeatures" || p.first == "Origin") continue;
                used.insert(p.second.Get("value"));
                auto in = o.inner.find(p.first);
                if(in != o.inner.end()) for(const Tag &tg : in->second) used.insert(tg.Get("value"));
            }
        }
        std::set<std::string> hidden = HiddenObjects();
        std::vector<const FcObject *> roots;
        for(const FcObject &o : objects) {
            if(used.count(o.name) || ShapeFileOf(o.name).empty()) continue;
            if(o.type.find("Sketch") != std::string::npos || o.type.compare(0, 5, "App::") == 0) continue;
            if(o.Prop("Visibility") && !o.Bool("Visibility")) continue;
            if(hidden.count(o.name)) continue;
            roots.push_back(&o);
        }
        if(roots.size() != 1) {
            if(roots.size() > 1) report.separateParts = (unsigned)roots.size();
            return;
        }
        const FcObject *r = roots[0];
        std::string end = r->type == "PartDesign::Body" ? r->Link("Tip") : r->name;
        if(end == previousFeature || end.empty()) return;
        if(LinkFreeCadShape(r->name, r->label + "-FreeCAD")) report.finishedFromFreeCad = r->label;
    }

    // A feature whose exact Boolean failed (or that came out as triangles
    // for another reason) was done with triangle meshes,
    // which on curved faces from FreeCAD can leave slivers sticking out. So
    // after it the part goes on from FreeCAD's own shape after that feature
    // (and anything built on it is exact again). Repeated until none is left.
    void ReplaceMeshFallbacks() {
        // (SOLVESPACE_FCSTDNOREPLACE: leave them, to see what fails.)
        if(getenv("SOLVESPACE_FCSTDNOREPLACE")) return;
        std::set<std::string> done;
        for(int pass = 0; pass < 50; pass++) {
            SS.GenerateAll(SolveSpaceUI::Generate::ALL);
            std::string feature;
            hGroup at = {};
            int bestOrder = INT_MAX;
            for(auto &fg : featureGroup) {
                Group *g = SK.group.FindByIdNoOops(fg.second);
                if(g == NULL || done.count(fg.first)) continue;
                // Its own Boolean failed, or it came out as triangles anyway
                // (a pattern repeats its source group's triangles).
                bool triangles = g->forceToMesh ||
                    (g->runningShell.surface.IsEmpty() && g->runningMesh.l.n > 0);
                if(!triangles) continue;
                if(g->order < bestOrder) { bestOrder = g->order; feature = fg.first; at = fg.second; }
            }
            if(feature.empty()) return;
            done.insert(feature);
            const FcObject *o = ObjectNamed(feature);
            SS.GW.activeGroup = at;
            if(o && LinkFreeCadShape(feature, o->label + "-FreeCAD")) {
                report.meshFallbacksReplaced.push_back(o->label);
            }
        }
    }

    void Run() {
        // The body's placement, if there's a body.
        double extent = 0;
        for(const FcObject &o : objects) {
            if(o.type == "PartDesign::Body") {
                if(const Tag *t = o.Prop("Placement")) body = PlacementFrom(*t);
            }
        }
        for(const FcSketch &s : sketches) {
            FcPlacement p = Global(s);
            extent = std::max(extent, p.pos.Magnitude());
            for(const FcGeo &g : s.geometry) {
                extent = std::max(extent, std::max(fabs(g.x0), fabs(g.y0)));
                extent = std::max(extent, std::max(fabs(g.x1), fabs(g.y1)));
                extent = std::max(extent, std::max(fabs(g.cx), fabs(g.cy)) + g.r);
            }
        }
        throughLength = std::max(10.0, 4 * extent);

        Group pg = NewGroup(Group::Type::DRAWING_3D, "FreeCAD placements");
        placementsGroup = AddGroupAfterActive(pg);

        bool manyBodies = !getenv("SOLVESPACE_FCSTDCHAINBODIES");
        // With several Bodies, those hidden in FreeCAD aren't built (if any
        // is shown).
        std::set<std::string> hiddenBodies;
        unsigned bodies = 0;
        {
            std::set<std::string> hidden = HiddenObjects();
            for(const FcObject &o : objects) {
                if(o.type != "PartDesign::Body") continue;
                bodies++;
                for(const std::string &m : o.Links("Group")) bodyOf[m] = o.name;
                if(hidden.count(o.name)) hiddenBodies.insert(o.name);
            }
            if(hiddenBodies.size() >= bodies) hiddenBodies.clear();
        }
        int stopAfter = getenv("SOLVESPACE_FCSTDSTOP") ? atoi(getenv("SOLVESPACE_FCSTDSTOP")) : -1;
        int done = 0;
        for(const FcObject &f : objects) {
            const std::string &t = f.type;
            if(stopAfter >= 0 && (t == "PartDesign::Pad" || t == "PartDesign::Pocket" ||
                                  t == "PartDesign::Revolution" || t == "PartDesign::Groove")) {
                if(done++ >= stopAfter) break;
                fprintf(stderr, "FCSTD building %s (%s)\n", f.label.c_str(), t.c_str());
            }
            if(!IsSolidFeature(t)) continue;
            auto bo = bodyOf.find(f.name);
            if(manyBodies && bo != bodyOf.end() && hiddenBodies.count(bo->second)) {
                report.hiddenBodyFeatures++;
                continue;
            }
            if(manyBodies && bo != bodyOf.end()) {
                if(!currentBody.empty() && bo->second != currentBody) {
                    // The next Body: its solid starts again.
                    FlushRun();
                    bodiesDone.push_back(currentBody);
                    restartSolid = true;
                    previousFeature.clear();
                    lastSolid = {};
                }
                currentBody = bo->second;
            }
            StartFrom(f);
            featureFailed = false;
            failedWhy.clear();
            bool known = true;
            if(t == "PartDesign::Pad" || t == "PartDesign::AdditiveExtrude") Extrusion(f, false);
            else if(t == "PartDesign::Pocket")                         Extrusion(f, true);
            else if(t == "PartDesign::Revolution")                     Revolve(f, false);
            else if(t == "PartDesign::Groove")                         Revolve(f, true);
            else if(t == "PartDesign::PolarPattern")                   Pattern(f, true);
            else if(t == "PartDesign::LinearPattern")                  Pattern(f, false);
            else if(t == "PartDesign::Mirrored")                       Mirrored(f);
            else known = false;
            if(known && !featureFailed && SS.GW.activeGroup != lastSolid) {
                // A safety net: a feature that SolveSpace "built" but that
                // made no solid from its sketch (a profile whose loops
                // didn't close, say), or that left the part empty, isn't
                // what FreeCAD has; FreeCAD's shape is used instead.
                Group *ag = SK.GetGroup(SS.GW.activeGroup);
                bool fromSketch = ag->type == Group::Type::EXTRUDE ||
                                  ag->type == Group::Type::LATHE ||
                                  ag->type == Group::Type::REVOLVE;
                if(fromSketch && ag->thisShell.IsEmpty() && ag->thisMesh.IsEmpty()) {
                    NotBuilt(t.substr(12) + " (its sketch made no solid here)");
                } else if(ag->IsMeshGroup() && ag->runningShell.IsEmpty() &&
                          ag->runningMesh.IsEmpty()) {
                    NotBuilt(t.substr(12) + " (left nothing of the part here)");
                }
            }
            if(known && !featureFailed) {
                if(SS.GW.activeGroup != lastSolid && SK.GetGroup(SS.GW.activeGroup)->IsMeshGroup()) {
                    lastSolid = SS.GW.activeGroup;
                    featureGroup[f.name] = lastSolid;
                }
                previousFeature = f.name;
                continue;
            }
            // Not built here (a fillet, a chamfer, a loft...): it comes from
            // FreeCAD's own shapes instead, with any others that follow it.
            std::string why = known ? failedWhy : t.substr(12);
            run.push_back(&f);
            runWhy[why]++;
            previousFeature = f.name;
        }
        FlushRun();
        if(bodiesDone.empty()) {
            FinishedPart();
        } else {
            // The Bodies before the last, alongside it, as FreeCAD's shapes
            // (their features stay in the groups above, but past each
            // Body's end it's the next Body that's built).
            for(const std::string &b : bodiesDone) {
                const FcObject *bo = ObjectNamed(b);
                if(LinkFreeCadShape(b, (bo ? bo->label : b) + "-FreeCAD",
                                    Group::CombineAs::ASSEMBLE)) {
                    report.otherBodies.push_back(bo ? bo->label : b);
                }
            }
        }
    }
};

static void FlushPendingRun() {
    if(buildingModel) buildingModel->FlushRun();
}

struct FcDocument {
    Platform::Path        path;
    std::string           zip;          // the whole file, for FreeCAD's shapes
    std::vector<FcSketch> sketches;     // only those with geometry
    std::vector<FcSketch> allSketches;
    std::vector<FcObject> objects;
    bool                  hasFeatures = false;
};
FcDocument fcDocument;
double lastImportMoved = 0;
std::string lastImportMovedWhat;

std::string Summary(const FcSketch &s) {
    unsigned lines = 0, arcs = 0, circles = 0, points = 0, other = 0;
    for(const FcGeo &g : s.geometry) {
        switch(g.kind) {
            case GeoKind::LINE:   lines++;   break;
            case GeoKind::ARC:    arcs++;    break;
            case GeoKind::CIRCLE: circles++; break;
            case GeoKind::POINT:  points++;  break;
            default:              other++;   break;
        }
    }
    std::string out;
    auto add = [&](unsigned n, const char *one, const char *many) {
        if(n == 0) return;
        if(!out.empty()) out += ", ";
        out += std::to_string(n) + " " + (n == 1 ? one : many);
    };
    add(lines, "line", "lines");
    add(arcs, "arc", "arcs");
    add(circles, "circle", "circles");
    add(points, "point", "points");
    add(other, "other curve", "other curves");
    add((unsigned)s.constraints.size(), "constraint", "constraints");
    return out;
}

} // namespace

//-----------------------------------------------------------------------------
// The interface.
//-----------------------------------------------------------------------------
size_t FcstdSketchCount() {
    return fcDocument.sketches.size();
}

std::string FcstdSketchName(size_t i) {
    if(i >= fcDocument.sketches.size()) return "";
    const FcSketch &s = fcDocument.sketches[i];
    return (s.label == s.name) ? s.label : s.label + " (" + s.name + ")";
}

std::string FcstdSketchSummary(size_t i) {
    if(i >= fcDocument.sketches.size()) return "";
    return Summary(fcDocument.sketches[i]);
}

std::string FcstdFileName() {
    return fcDocument.path.FileName();
}

void ImportFcstdSketch(size_t i, std::string *quiet) {
    if(i >= fcDocument.sketches.size()) return;
    if(!SS.GW.LockedInWorkplane()) {
        Error(_("To import a FreeCAD sketch, first activate a workplane "
                "(for example, choose Sketch > In Workplane)."));
        return;
    }
    const FcSketch &s = fcDocument.sketches[i];
    SS.UndoRemember();
    FcImporter imp(s);
    imp.Run();

    SS.GW.ClearSelection();
    SS.MarkGroupDirty(SS.GW.activeGroup);
    SS.GenerateAll(SolveSpaceUI::Generate::UNTIL_ACTIVE);
    SS.GW.Invalidate();
    SS.ScheduleShowTW();

    // The solve shouldn't have moved anything: FreeCAD saved the sketch solved.
    double moved = 0;
    lastImportMovedWhat.clear();
    for(auto &pe : imp.expected) {
        Entity *e = SK.entity.FindByIdNoOops(pe.first);
        if(!e) continue;
        Vector now = e->PointGetNum();
        double d = now.Minus(pe.second).Magnitude();
        if(d > moved) {
            moved = d;
            lastImportMovedWhat = ssprintf("entity %08x from (%.6f %.6f %.6f) to (%.6f %.6f %.6f)",
                pe.first.v, pe.second.x, pe.second.y, pe.second.z, now.x, now.y, now.z);
        }
    }
    lastImportMoved = moved;

    std::string report = ssprintf(
        "Imported sketch '%s' from %s: %s.\n\n%u of its %u constraints were carried across",
        FcstdSketchName(i).c_str(), FcstdFileName().c_str(), Summary(s).c_str(), imp.carried,
        (unsigned)s.constraints.size());
    if(imp.references) report += ssprintf(" (%u as reference dimensions)", imp.references);
    report += ".";
    if(!imp.notCarried.empty()) {
        report += "\n\nNot carried across (the geometry is still where FreeCAD put it):";
        for(auto &nc : imp.notCarried) report += ssprintf("\n  %u %s", nc.second, nc.first.c_str());
    }
    if(imp.otherGeometry) {
        report += ssprintf("\n\n%u curves of other kinds (ellipses, splines and so on) "
                           "were left out.", imp.otherGeometry);
    }
    if(imp.inactive) report += ssprintf("\n\n%u inactive constraints were left out.", imp.inactive);
    if(imp.valueMismatches) {
        report += ssprintf("\n\n%u dimensions differ from FreeCAD's stored value; they take "
                           "the value the geometry has.", imp.valueMismatches);
    }
    if(quiet) { *quiet = report; return; }
    Message("%s", report.c_str());
}

bool fcstdRebuilding = false;
bool fcstdGroupSettingUp = false;

std::string RebuildFcstdModel(FcModelReport *out) {
    SS.UndoRemember();
    FcModel model(fcDocument.allSketches, fcDocument.objects);
    model.zip = &fcDocument.zip;
    model.partsDir = fcDocument.path.Parent().Join(fcDocument.path.FileStem() + "-FreeCAD");
    fcstdRebuilding = true;
    buildingModel = &model;
    model.Run();
    model.ReplaceMeshFallbacks();
    buildingModel = NULL;
    SS.GW.ClearSelection();
    SS.GenerateAll(SolveSpaceUI::Generate::ALL);
    fcstdRebuilding = false;
    for(hGroup hg : SK.groupOrder) {
        Group *g = SK.GetGroup(hg);
        if(g->forceToMesh) model.report.meshGroups++;
    }
    SS.GW.Invalidate();
    SS.ScheduleShowTW();
    if(out) *out = model.report;
    const FcModelReport &r = model.report;
    std::string text = ssprintf(
        "Rebuilt the FreeCAD part from %s: %u sketches, %u extrusions, %u revolves, "
        "%u patterns, %u mirrored.\n\n"
        "%u of the sketches' %u constraints were carried across.",
        fcDocument.path.FileName().c_str(), r.sketches, r.extrusions, r.revolves, r.patterns, r.mirrors,
        r.constraintsCarried, r.constraintsTotal);
    if(!r.meshFallbacksReplaced.empty()) {
        text += "\n\nSolveSpace's exact surfaces couldn't make these, so after each the part "
                "goes on from FreeCAD's own shape (changing them won't reach past them):";
        for(auto &m : r.meshFallbacksReplaced) text += "\n  " + m;
    }
    if(!r.fromFreeCad.empty()) {
        text += "\n\nSolveSpace can't build these, so at each of them the part is FreeCAD's own "
                "shape (a linked group). Features after them are built on it; changes to "
                "features before them don't reach past them:";
        for(auto &ff : r.fromFreeCad) text += ssprintf("\n  %u %s", ff.second, ff.first.c_str());
        text += "\nThe shapes are kept in " + fcDocument.path.FileStem() + "-FreeCAD, beside "
                "the FreeCAD file.";
    }
    if(r.basesFromFreeCad > 0) {
        text += ssprintf("\n\n%u features were made in FreeCAD on something other than the "
                         "feature before them (a Part workbench object, say): they are built "
                         "here on FreeCAD's shape of it.", r.basesFromFreeCad);
    }
    if(!r.finishedFromFreeCad.empty()) {
        text += "\n\nThe finished part in FreeCAD is " + r.finishedFromFreeCad +
                ", which isn't a PartDesign feature: the last group is FreeCAD's shape of it.";
    }
    if(r.hiddenBodyFeatures) {
        text += ssprintf("\n\n%u features of Bodies hidden in FreeCAD were left out.",
                         r.hiddenBodyFeatures);
    }
    if(!r.otherBodies.empty()) {
        std::string names;
        for(const std::string &n : r.otherBodies) names += (names.empty() ? "" : ", ") + n;
        text += ssprintf("\n\nThe document holds %u Bodies, each its own solid in FreeCAD. "
                         "Each was built in turn, starting the solid again; the last is the "
                         "one built here, and FreeCAD's shapes of the others (%s) are put "
                         "alongside it at the end.",
                         (unsigned)r.otherBodies.size() + 1, names.c_str());
    }
    if(r.separateParts > 1) {
        text += ssprintf("\n\nThe document holds %u separate parts; their features have all "
                         "been built one after another, which may not be what FreeCAD shows.",
                         r.separateParts);
    }
    if(!r.notRebuilt.empty()) {
        text += "\n\nFeatures SolveSpace can't build, left out:";
        for(auto &nr : r.notRebuilt) text += ssprintf("\n  %u %s", nr.second, nr.first.c_str());
    }
    if(!r.approximated.empty()) {
        text += "\n\nApproximated:";
        for(auto &a : r.approximated) text += "\n  " + a;
    }
    return text;
}

void ImportFcstdModel() {
    std::string text = RebuildFcstdModel(NULL);
    Message("%s", text.c_str());
}

void ImportFcstd(const Platform::Path &filename) {
    std::string zip, xml;
    if(!ReadFile(filename, &zip)) {
        Error(_("Couldn't read from '%s'."), filename.raw.c_str());
        return;
    }
    if(!ZipMember(zip, "Document.xml", &xml)) {
        Error(_("'%s' isn't a FreeCAD document (no Document.xml in it)."),
              filename.raw.c_str());
        return;
    }
    std::vector<FcSketch> all;
    std::vector<FcObject> objects;
    if(!ReadFcDocument(xml, &all, &objects)) {
        Error(_("The FreeCAD document '%s' couldn't be read."), filename.raw.c_str());
        return;
    }
    fcDocument.path = filename;
    fcDocument.zip = zip;
    fcDocument.sketches.clear();
    for(FcSketch &s : all) {
        if(!s.geometry.empty()) fcDocument.sketches.push_back(s);
    }
    fcDocument.allSketches = all;
    fcDocument.objects = objects;
    fcDocument.hasFeatures = false;
    for(const FcObject &o : objects) {
        if(o.type == "PartDesign::Pad" || o.type == "PartDesign::Pocket" ||
           o.type == "PartDesign::Revolution" || o.type == "PartDesign::Groove") {
            fcDocument.hasFeatures = true;
        }
    }
    if(fcDocument.hasFeatures) {
        // A PartDesign part: rebuild it as FreeCAD built it.
        ImportFcstdModel();
        return;
    }
    if(fcDocument.sketches.empty()) {
        Message(_("The FreeCAD document '%s' has no sketches with geometry in it."),
                filename.FileName().c_str());
        return;
    }
    if(fcDocument.sketches.size() == 1) {
        ImportFcstdSketch(0);
        return;
    }
    // Several: the text window lists them, each with a link that imports it.
    SS.TW.GoToScreen(TextWindow::Screen::FCSTD_SKETCHES);
    SS.ScheduleShowTW();
}

// A check without the desktop (SOLVESPACE_FCSTDCHECK=file or file|which):
// each sketch (or the one named, or numbered) is imported into the new
// file's workplane and solved; the result goes to stdout, then it's undone.
static int PrintFcstdGroups() {
    int bad = 0;
    for(hGroup hg : SK.groupOrder) {
        Group *g = SK.GetGroup(hg);
        bool ok = g->solved.how == SolveResult::OKAY ||
                  (g->allowRedundant && g->solved.how == SolveResult::REDUNDANT_OKAY);
        std::string how = ok ? (g->solved.how == SolveResult::OKAY ? "okay" : "okay (redundant)")
                             : ssprintf("NOT OKAY (%d)", (int)g->solved.how);
        if(!ok) bad++;
        if(g->booleanFailed) bad++;
        SMesh m = {};
        if(g->runningMesh.l.n > 0) m.MakeFromCopyOf(&g->runningMesh);
        else g->runningShell.TriangulateInto(&m);
        Vector lo = Vector::From( 1e30,  1e30,  1e30), hi = lo.ScaledBy(-1);
        for(const STriangle &tr : m.l) {
            for(Vector p : { tr.a, tr.b, tr.c }) {
                lo = Vector::From(std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z));
                hi = Vector::From(std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z));
            }
        }
        printf("FCSTD group %-22s type %4u: solve %s, dof %d%s%s", g->DescriptionString().c_str(),
               (unsigned)g->type, how.c_str(), g->solved.dof, g->booleanFailed ? ", BOOLEAN FAILED" : "",
               g->forceToMesh ? ", MESH" : "");
        if(m.l.n > 0) {
            printf(", vol %.3f bbox (%.3f %.3f %.3f)-(%.3f %.3f %.3f)", m.CalculateVolume(),
                   lo.x, lo.y, lo.z, hi.x, hi.y, hi.z);
        }
        SMesh tm = {};
        g->thisShell.TriangulateInto(&tm);
        if(tm.l.n == 0 && g->thisMesh.l.n > 0) tm.MakeFromCopyOf(&g->thisMesh);
        if(tm.l.n > 0) printf(", tool vol %.3f", tm.CalculateVolume());
        tm.Clear();
        printf("\n");
        m.Clear();
    }
    return bad;
}

int FcstdSelfCheck(const char *spec) {
    std::string arg = spec, which;
    size_t bar = arg.find('|');
    if(bar != std::string::npos) { which = arg.substr(bar + 1); arg = arg.substr(0, bar); }
    Platform::Path filename = Platform::Path::From(arg);
    if(which == "reload") {
        // A rebuilt part saved earlier: open it and regenerate.
        if(!SS.LoadFromFile(filename)) { printf("FCSTD can't load %s\n", arg.c_str()); return 1; }
        SS.GenerateAll(SolveSpaceUI::Generate::ALL);
        int bad = PrintFcstdGroups();
        if(const char *step = getenv("SOLVESPACE_FCSTDSTEP")) {
            // The exact surfaces of the finished part, as a STEP file.
            SS.GW.activeGroup = SK.groupOrder[SK.groupOrder.n - 1];
            SS.GenerateAll(SolveSpaceUI::Generate::ALL);
            Group *ag = SK.GetGroup(SS.GW.activeGroup);
            if(ag->runningShell.surface.IsEmpty()) {
                printf("FCSTD step: no exact surfaces (the part is triangles: %d)\n",
                       ag->runningMesh.l.n);
            } else {
                StepFileWriter sfw = {};
                sfw.ExportSurfacesTo(Platform::Path::From(step));
                printf("FCSTD step: %d surfaces written to %s\n",
                       ag->runningShell.surface.n, step);
            }
        }
        if(const char *stl = getenv("SOLVESPACE_FCSTDSTL")) {
            SS.GW.activeGroup = SK.groupOrder[SK.groupOrder.n - 1];
            if(const char *at = getenv("SOLVESPACE_FCSTDSTLAT")) {
                for(hGroup hg : SK.groupOrder) {
                    if(SK.GetGroup(hg)->DescriptionString().find(at) != std::string::npos) {
                        SS.GW.activeGroup = hg;
                    }
                }
            }
            SS.GenerateAll(SolveSpaceUI::Generate::ALL);
            // (Written here: ExportMeshTo would stop to warn about open edges.)
            Group *ag = SK.GetGroup(SS.GW.activeGroup);
            SMesh sm = {};
            if(ag->runningMesh.l.n > 0) sm.MakeFromCopyOf(&ag->runningMesh);
            else ag->runningShell.TriangulateInto(&sm);
            if(FILE *f = fopen(stl, "wb")) {
                char header[80] = "SolveSpace FreeCAD check";
                fwrite(header, 1, 80, f);
                uint32_t n = (uint32_t)sm.l.n;
                fwrite(&n, 4, 1, f);
                for(const STriangle &tr : sm.l) {
                    float v[12] = { 0, 0, 0,
                        (float)tr.a.x, (float)tr.a.y, (float)tr.a.z,
                        (float)tr.b.x, (float)tr.b.y, (float)tr.b.z,
                        (float)tr.c.x, (float)tr.c.y, (float)tr.c.z };
                    fwrite(v, 4, 12, f);
                    uint16_t attr = 0;
                    fwrite(&attr, 2, 1, f);
                }
                fclose(f);
            }
            sm.Clear();
            printf("FCSTD exported %s\n", stl);
        }
        fflush(stdout);
        return bad ? 2 : 0;
    }
    std::string zip, xml;
    std::vector<FcSketch> all;
    if(!ReadFile(filename, &zip) || !ZipMember(zip, "Document.xml", &xml) ||
       !ReadFcDocument(xml, &all)) {
        printf("FCSTD can't read %s\n", arg.c_str());
        return 1;
    }
    fcDocument.path = filename;
    fcDocument.zip = zip;
    fcDocument.sketches.clear();
    for(FcSketch &s : all) if(!s.geometry.empty()) fcDocument.sketches.push_back(s);
    printf("FCSTD %s: %zu sketches, %zu with geometry\n", filename.FileName().c_str(),
           all.size(), fcDocument.sketches.size());
    if(which == "model") {
        std::vector<FcSketch> all2;
        std::vector<FcObject> objects;
        ReadFcDocument(xml, &all2, &objects);
        fcDocument.allSketches = all2;
        fcDocument.objects = objects;
        std::string text = RebuildFcstdModel(NULL);
        int bad = PrintFcstdGroups();
        printf("%s\n", text.c_str());
        if(const char *save = getenv("SOLVESPACE_FCSTDSAVE")) {
            if(*save) printf("FCSTD saved %s: %d\n", save, SS.SaveToFile(Platform::Path::From(save)));
        }
        fflush(stdout);
        return bad ? 2 : 0;
    }
    int failures = 0;
    for(size_t i = 0; i < fcDocument.sketches.size(); i++) {
        const FcSketch &s = fcDocument.sketches[i];
        if(!which.empty() && which != s.name && which != std::to_string(i)) continue;
        std::string report;
        ImportFcstdSketch(i, &report);
        Group *g = SK.GetGroup(SS.GW.activeGroup);
        const char *how = "?";
        switch(g->solved.how) {
            case SolveResult::OKAY:                     how = "okay"; break;
            case SolveResult::DIDNT_CONVERGE:           how = "DIDN'T CONVERGE"; break;
            case SolveResult::REDUNDANT_OKAY:           how = "REDUNDANT (okay)"; break;
            case SolveResult::REDUNDANT_DIDNT_CONVERGE: how = "REDUNDANT, DIDN'T CONVERGE"; break;
            case SolveResult::TOO_MANY_UNKNOWNS:        how = "TOO MANY UNKNOWNS"; break;
            case SolveResult::UNKNOWN_NAME:             how = "UNKNOWN NAME"; break;
        }
        if(g->solved.how != SolveResult::OKAY) failures++;
        if(lastImportMoved > 1e-3) {
            failures++;
            printf("FCSTD   moved most: %s\n", lastImportMovedWhat.c_str());
        }
        printf("FCSTD sketch %zu '%s': solve %s, dof %d, largest point movement %.6f mm\n%s\n\n",
               i, FcstdSketchName(i).c_str(), how, g->solved.dof, lastImportMoved, report.c_str());
        SS.UndoUndo();
        SS.GenerateAll(SolveSpaceUI::Generate::UNTIL_ACTIVE);
    }
    fflush(stdout);
    return failures ? 2 : 0;
}

}
