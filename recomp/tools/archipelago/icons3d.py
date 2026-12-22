# The copy-ability icons as extruded solids, for ap_icons.inc.
import math, sys, numpy as np
from shapely.geometry import Polygon, Point, box
from shapely.ops import unary_union
from shapely import affinity
from shapely.geometry.polygon import orient
import mapbox_earcut as earcut

Q = 5  # quarter-circle segments: circles of 20 sides
def circ(x, y, r, q=Q): return Point(x, y).buffer(r, quad_segs=q)

def shapes():
    S = {}
    # Burning: a drop with a hole
    drop = unary_union([circ(0, -16, 33), Polygon([(0, 52), (-28.5, -2), (28.5, -2)])]).convex_hull
    S['Burning'] = ([drop.difference(circ(0, -18, 11, 3))], [], 0xEB2D3C)
    # Stone: a rounded block, wider at the top
    S['Stone'] = ([Polygon([(-34, 34), (34, 34), (27, -34), (-27, -34)]).buffer(7, quad_segs=2)], [], 0x9A4A3E)
    # Ice: a snowman, white eyes
    S['Ice'] = ([unary_union([circ(0, 22, 25), circ(0, -20, 32)])], [circ(-9, 26, 5, 2), circ(9, 26, 5, 2)], 0x46A5EB)
    # Needle: an arrowhead
    S['Needle'] = ([Polygon([(0, 52), (31, -48), (0, -26), (-31, -48)])], [], 0xF07823)
    # Bomb: ball, cap and nub
    S['Bomb'] = ([unary_union([circ(0, -10, 37), box(-11, 22, 11, 36), box(-4, 36, 4, 46)])], [], 0x4B4B3C)
    # Spark: a bolt
    S['Spark'] = ([Polygon([(-18, 50), (32, 50), (8, 10), (30, 10), (-22, -52), (-4, -8), (-26, -8)])], [], 0xF5B41E)
    # Cutter: a crescent opening to the right
    S['Cutter'] = ([circ(0, 0, 48, 6).difference(circ(19, 0, 41, 6))], [], 0x5AA032)
    return S

HALF = 11.0  # half the depth (design units; the icons are ~100 high)

def solid(poly, half):
    """Triangles (each 3 x (pos, normal)) of poly extruded from -half to +half."""
    poly = orient(poly.simplify(0.4), 1.0)  # exterior CCW, holes CW
    tris = []
    rings = [list(poly.exterior.coords)[:-1]] + [list(r.coords)[:-1] for r in poly.interiors]
    flat = np.array([p for r in rings for p in r], dtype=np.float64)
    ends = np.cumsum([len(r) for r in rings]).astype(np.uint32)
    idx = earcut.triangulate_float64(flat, ends).reshape(-1, 3)
    for a, b, c in idx:
        A, B, C = flat[a], flat[b], flat[c]
        if (B[0]-A[0])*(C[1]-A[1]) - (B[1]-A[1])*(C[0]-A[0]) < 0: B, C = C, B
        tris.append([((*A, half), (0, 0, 1)), ((*B, half), (0, 0, 1)), ((*C, half), (0, 0, 1))])
        tris.append([((*A, -half), (0, 0, -1)), ((*C, -half), (0, 0, -1)), ((*B, -half), (0, 0, -1))])
    for r in rings:
        n = len(r)
        for i in range(n):
            a, b = r[i], r[(i + 1) % n]
            dx, dy = b[0]-a[0], b[1]-a[1]
            L = math.hypot(dx, dy) or 1
            nm = (dy/L, -dx/L, 0)
            af, bf, ab, bb = (*a, half), (*b, half), (*a, -half), (*b, -half)
            # counter-clockwise seen from outside (normal nm)
            tris.append([(af, nm), (ab, nm), (bb, nm)])
            tris.append([(af, nm), (bb, nm), (bf, nm)])
    return tris

def batches(tris, limit=32):
    out, cur, verts = [], [], {}
    for t in tris:
        keys = [(tuple(np.round(p, 2)), n) for p, n in t]
        new = [k for k in dict.fromkeys(keys) if k not in verts]
        if len(verts) + len(new) > limit:
            out.append((list(verts), cur)); cur, verts = [], {}
            new = list(dict.fromkeys(keys))
        for k in new: verts[k] = len(verts)
        cur.append([verts[k] for k in keys])
    if cur: out.append((list(verts), cur))
    return out

def check_winding(tris):
    bad = 0
    for t in tris:
        (A, n), (B, _), (C, _) = t
        A, B, C = map(np.array, (A, B, C))
        if np.dot(np.cross(B-A, C-A), n) <= 0: bad += 1
    return bad

if __name__ == '__main__':
    S = shapes()
    if sys.argv[1] == 'preview':
        import matplotlib; matplotlib.use('Agg'); import matplotlib.pyplot as plt
        from mpl_toolkits.mplot3d.art3d import Poly3DCollection
        fig = plt.figure(figsize=(21, 4.5))
        for i, (name, (bodies, eyes, col)) in enumerate(S.items()):
            ax = fig.add_subplot(1, 7, i+1, projection='3d')
            for parts, c, h in ((bodies, col, HALF), (eyes, 0xFFFFFF, HALF+0.8)):
                for p in parts:
                    T = solid(p, h)
                    P = np.array([[(v[0][0], -v[0][2], v[0][1]) for v in t] for t in T]); N0 = np.array([t[0][1] for t in T]); N = np.stack([N0[:,0], -N0[:,2], N0[:,1]], 1)
                    l = np.clip(N @ np.array([0.4, -0.8, 0.5]), 0.25, 1)[:, None]
                    rgb = np.array([(c >> 16) & 255, (c >> 8) & 255, c & 255]) / 255
                    ax.add_collection3d(Poly3DCollection(P, facecolors=np.clip(rgb*l, 0, 1), edgecolor='none'))
            ax.set_xlim(-55, 55); ax.set_ylim(-55, 55); ax.set_zlim(-55, 55); ax.view_init(12, -70); ax.set_box_aspect((1,1,1)); ax.axis('off'); ax.set_title(name)
        plt.savefig(sys.argv[2], dpi=70, bbox_inches='tight')
        for name, (bodies, eyes, col) in S.items():
            T = sum((solid(p, HALF) for p in bodies), [])
            print(name, 'tris', len(T), 'bad winding', check_winding(T), 'batches', len(batches(T)))

def emit(path):
    S = shapes()
    V, B, T = [], [], []
    names = list(S)
    for icon, name in enumerate(names):
        bodies, eyes, col = S[name]
        for parts, c, h in ((bodies, col, HALF), (eyes, 0xFFFFFF, HALF + 1.0)):
            for p in parts:
                for verts, tris in batches(solid(p, h)):
                    B.append((icon, c, len(V), len(verts), len(T), len(tris)))
                    for (pos, n) in verts:
                        V.append((round(pos[0]*4), round(pos[1]*4), round(pos[2]*4),
                                  round(n[0]*127), round(n[1]*127), round(n[2]*127)))
                    T.extend(tris)
    o = ["// Generated by tools (icons3d.py): the copy-ability icons as solids. Do not edit.",
         "// Order: " + ", ".join(names) + " (abilities 1-7). Positions in quarter units (icons ~100 high).",
         "struct IconVertex { int16_t x, y, z; int8_t nx, ny, nz; };",
         "struct IconBatch { uint8_t icon; uint32_t color; uint16_t vfirst; uint8_t vcount; uint16_t tfirst; uint8_t tcount; };",
         "const IconVertex kIconVertices[] = {"]
    o += ["    {%d, %d, %d, %d, %d, %d}," % v for v in V]
    o += ["};", "const IconBatch kIconBatches[] = {"]
    o += ["    {%d, 0x%06X, %d, %d, %d, %d}," % b for b in B]
    o += ["};", "const uint8_t kIconTriangles[][3] = {"]
    o += ["    {%d, %d, %d}," % tuple(t) for t in T]
    o += ["};"]
    open(path, 'w').write("\n".join(o) + "\n")
    print(len(V), 'vertices', len(B), 'batches', len(T), 'triangles', file=sys.stderr)

if __name__ == '__main__' and sys.argv[1] == 'emit':
    emit(sys.argv[2])
