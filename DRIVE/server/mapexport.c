/*
 * mapexport.c - The whole world from above, as a PDF or SVG file.
 *
 *	drive_server -map world.pdf
 *	drive_server -map world.svg
 *
 * Every scene the scene files define is made ready, the way a car
 * driving up to it would make it, and drawn through the server's null
 * HW display with some of its calls replaced.  Instead of drawing, they
 * keep each polygon as seen from straight above.  So the map has the
 * real scene geometry, the same that the 3D view and the live map draw.
 *
 * Polygons are shaded by the midday sun, as on the live map, and sorted
 * so higher ones cover lower ones: first the terrain, then what is
 * painted on it (roads, grass, ponds), then everything standing on it.
 * They are written as vector paths, one 2000 ft scene to the inch,
 * with the scene file names, a scale bar and a north arrow.  North,
 * world +Z, is up, and +X is to the right, as on the live map.
 *
 * The scenes no file defines are made up at random as a car reaches
 * them, different in each game, so the map leaves them as grey squares.
 * Where two files define the same scene, the server keeps the one it
 * reads first, in the order the system lists the files.  So there the
 * map, like the game, can differ from one computer to another.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>
#include <time.h>
#ifdef WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif
#include "global.h"
#include "object.h"
#include "scene.h"
#include "connection.h"
#include "message.h"
#include "newMessage.h"
#include "drive_server.h"
#include "filenames.h"

#define FT_PER_INCH	2000.0		/* One scene to the inch */
#define PT_PER_FT	(72.0 / FT_PER_INCH)
#define UNITS_PER_FT	10		/* Coordinates are written in 0.1 ft */
#define MARGIN		54.0		/* points round the map */
#define TITLE_SPACE	40.0		/* points above it for the title */
#define MIN_AREA	0.05		/* square feet; less is a wall, edge on */
#define MAX_DEPTH	64		/* matrix stack */
#define RUN_LIMIT	2000		/* subpaths in one PDF fill */

/* Shading, as the live map: daylight_map_light() in the client */
#define AMBIENT		0.5
#define SUN		0.8

/* The grass has a random color at each corner of each 286 ft square.  On
 * a map that much speckle hides the roads, so keep only this much of how
 * far each corner is from the average.
 */
#define CALM		0.35

enum { LAYER_GROUND, LAYER_PAINT, LAYER_STANDING };
enum { FACE_FILL, FACE_LINE };

typedef struct {
    float key;			/* Average height: higher covers lower */
    int seq;			/* Drawing order, for equal heights */
    int first;			/* First point, in pts[] */
    int n;			/* Points */
    unsigned char layer, kind;
    unsigned char rgb[3], alpha;
    unsigned char smooth;	/* Has a color at each corner */
    unsigned char calm;		/* Grass, whose colors are toned down */
    unsigned char seam;		/* Covers the ground edge to edge with others */
} Face;

static Face *faces;
static int numFaces, maxFaces;
static float *pts;		/* x, z pairs, in world feet */
static int numPts, maxPts;

/* For each point of a smooth face: its color, unlit, and how lit it is */
static float *vrgb, *vlit;
static int maxVrgb, maxVlit;
static float calmMean[3];

/* What the replaced display calls keep track of */
static int recording;
static float matStack[MAX_DEPTH][4][4];
static int depth;		/* matStack[0] is the identity */
static unsigned int invisIncl, invisExcl;
static float curColor[3] = { 1.0, 1.0, 1.0 };
static float curTransp;
static int curFlags;
static int curLayer;
static int curCalm;
static float *world;		/* Scratch: one primitive's vertices */
static int maxWorld;

static void *grow(void *p, int *max, int need, int size)
{
    int n = *max ? *max : 1024;

    if (need <= *max) return p;
    while (n < need) n *= 2;
    p = realloc(p, (size_t)n * size);
    if (!p) {
	fprintf(stderr, "Map: out of memory\n");
	exit(1);
    }
    *max = n;
    return p;
}

/****************************************************************************
 * Keeping polygons.  Each one is put into world coordinates by the
 * matrix stack and kept as its outline on the ground, X and Z.
 */

static float (*topMatrix(void))[4]
{
    return matStack[depth < MAX_DEPTH ? depth : MAX_DEPTH - 1];
}

/* World coordinates for n vertices of size wpv, into world[] */
static float *toWorld(const float *data, int wpv, int n)
{
    float (*m)[4] = topMatrix();
    float *w;
    int i;

    world = grow(world, &maxWorld, 3 * n, sizeof(float));
    for (i = 0, w = world; i < n; i++, data += wpv, w += 3) {
	w[0] = data[0]*m[0][0] + data[1]*m[1][0] + data[2]*m[2][0] + m[3][0];
	w[1] = data[0]*m[0][1] + data[1]*m[1][1] + data[2]*m[2][1] + m[3][1];
	w[2] = data[0]*m[0][2] + data[1]*m[1][2] + data[2]*m[2][2] + m[3][2];
    }
    return world;
}

static unsigned char toByte(float v)
{
    if (v <= 0.0) return 0;
    if (v >= 1.0) return 255;
    return (unsigned char)(v * 255.0 + 0.5);
}

static Face *newFace(int n)
{
    Face *f;

    faces = grow(faces, &maxFaces, numFaces + 1, sizeof(Face));
    pts = grow(pts, &maxPts, numPts + 2 * n, sizeof(float));
    vrgb = grow(vrgb, &maxVrgb, (numPts / 2 + n) * 3, sizeof(float));
    vlit = grow(vlit, &maxVlit, numPts / 2 + n, sizeof(float));
    f = &faces[numFaces];
    f->seq = numFaces++;
    f->first = numPts;
    f->n = n;
    f->layer = curLayer;
    f->alpha = toByte(1.0 - curTransp);
    f->smooth = 0;
    f->calm = 0;
    f->seam = 0;
    numPts += 2 * n;
    return f;
}

/* A line through n world points, color as is */
static void keepLine(const float *w, int n)
{
    Face *f;
    float y = 0.0;
    int i;

    if (n < 2) return;
    f = newFace(n);
    f->kind = FACE_LINE;
    for (i = 0; i < n; i++) {
	pts[f->first + 2*i] = w[3*i];
	pts[f->first + 2*i + 1] = w[3*i + 2];
	y += w[3*i + 1];
    }
    f->key = y / n;
    f->rgb[0] = toByte(curColor[0]);
    f->rgb[1] = toByte(curColor[1]);
    f->rgb[2] = toByte(curColor[2]);
}

/* How brightly the sun lights a surface facing (nx, ny, nz), up or down,
 * as two-sided lighting does.
 */
static float sunLight(float nx, float ny, float nz)
{
    float len = sqrt(nx*nx + ny*ny + nz*nz), lit;

    if (len <= 0.0) return AMBIENT + SUN * SUN_DIRECTION_Y;
    if (ny < 0.0) len = -len;
    lit = (nx*SUN_DIRECTION_X + ny*SUN_DIRECTION_Y + nz*SUN_DIRECTION_Z) / len;
    if (lit < 0.0) lit = 0.0;
    return ((curFlags & HW_SURF_EMISSIVE) ? 1.0 : AMBIENT) + SUN * lit;
}

/* The polygon of vertices idx[0..n-1] (0..n-1 if idx is NULL) of a
 * primitive's data, whose world coordinates are in w[].  A color at each
 * corner makes a smooth face, shaded from corner to corner in a PDF, as
 * the game shades it.  So does a normal at each corner, in the terrain:
 * hills and rocks.  Roads and trees stay flat, as each smooth run between
 * flat faces costs a PDF object of its own.
 */
static void keepPolygon(const float *data, int flags, int wpv,
    const float *w, const int *idx, int n)
{
    float nx = 0.0, ny = 0.0, nz = 0.0, y = 0.0, k, kv, cof[3][3];
    float (*m)[4];
    const float *p, *q;
    hwVertexOffsets offs;
    Face *f;
    int i, j, a, b, c;

    if (n < 3) return;

    /* Newell's normal; its Y is minus twice the area seen from above */
    for (i = 0; i < n; i++) {
	a = idx ? idx[i] : i;
	b = idx ? idx[(i + 1) % n] : (i + 1) % n;
	p = w + 3*a;
	q = w + 3*b;
	nx += (p[1] - q[1]) * (p[2] + q[2]);
	ny += (p[2] - q[2]) * (p[0] + q[0]);
	nz += (p[0] - q[0]) * (p[1] + q[1]);
	y += p[1];
    }
    if (fabs(ny) * 0.5 < MIN_AREA) return;

    if (curFlags & HW_SURF_WIREFRAME) {
	float *loop;

	loop = malloc(3 * (n + 1) * sizeof(float));
	if (!loop) return;
	for (i = 0; i <= n; i++) {
	    a = idx ? idx[i % n] : i % n;
	    memcpy(loop + 3*i, w + 3*a, 3 * sizeof(float));
	}
	keepLine(loop, n + 1);
	free(loop);
	return;
    }

    f = newFace(n);
    f->kind = FACE_FILL;
    f->key = y / n;
    k = sunLight(nx, ny, nz);

    /* Counterclockwise from above, X right and Z up, so that polygons of
     * one color can share a fill without cancelling each other out.
     */
    for (i = 0; i < n; i++) {
	j = (ny < 0.0) ? i : n - 1 - i;
	a = idx ? idx[j] : j;
	pts[f->first + 2*i] = w[3*a];
	pts[f->first + 2*i + 1] = w[3*a + 2];
    }

    if (!(flags & HW_DATA_RGB)
	    && (!(flags & HW_DATA_NORMALS) || curLayer != LAYER_GROUND)) {
	f->rgb[0] = toByte(curColor[0] * k);
	f->rgb[1] = toByte(curColor[1] * k);
	f->rgb[2] = toByte(curColor[2] * k);
	return;
    }

    /* Each corner lit by its own normal where it has one, as in the game.
     * Normals turn with the cofactors of the matrix, as in OpenGL, so that
     * they stay square to a surface that the matrix stretches.
     */
    (void)hwGetVertexOffsets(flags, &offs);
    m = topMatrix();
    for (c = 0; c < 3; c++) {
	int c1 = (c + 1) % 3, c2 = (c + 2) % 3;

	cof[c][0] = m[c1][1]*m[c2][2] - m[c1][2]*m[c2][1];
	cof[c][1] = m[c1][2]*m[c2][0] - m[c1][0]*m[c2][2];
	cof[c][2] = m[c1][0]*m[c2][1] - m[c1][1]*m[c2][0];
    }
    f->smooth = 1;
    f->calm = curCalm && (flags & HW_DATA_RGB);
    for (i = 0; i < n; i++) {
	j = (ny < 0.0) ? i : n - 1 - i;
	a = idx ? idx[j] : j;
	p = data + wpv * a;
	kv = k;
	if ((flags & HW_DATA_NORMALS) && curLayer == LAYER_GROUND) {
	    q = p + offs.normal;
	    kv = sunLight(q[0]*cof[0][0] + q[1]*cof[1][0] + q[2]*cof[2][0],
			  q[0]*cof[0][1] + q[1]*cof[1][1] + q[2]*cof[2][1],
			  q[0]*cof[0][2] + q[1]*cof[1][2] + q[2]*cof[2][2]);
	}
	vlit[f->first / 2 + i] = kv;
	for (c = 0; c < 3; c++) {
	    vrgb[3 * (f->first / 2 + i) + c] =
		(flags & HW_DATA_RGB) ? p[offs.rgb + c] : curColor[c];
	}
    }
}

/* Corner i of a smooth face, lit */
static void cornerColor(const Face *f, int i, unsigned char *rgb)
{
    int pt = f->first / 2 + i, c;
    float v;

    for (c = 0; c < 3; c++) {
	v = vrgb[3*pt + c];
	if (f->calm) v = calmMean[c] + (v - calmMean[c]) * CALM;
	rgb[c] = toByte(v * vlit[pt]);
    }
}

/* Once all is drawn: the average grass color, and each smooth face's
 * color where it can have only one (SVG).  A face whose corners all came
 * out the same, a flat side of something, is filled plainly.
 */
static void finishColors(void)
{
    double sum[3] = { 0.0, 0.0, 0.0 };
    unsigned char rgb[3];
    long n = 0;
    int i, j, c, acc[3];

    for (i = 0; i < numFaces; i++) {
	if (!faces[i].calm) continue;
	for (j = 0; j < faces[i].n; j++, n++) {
	    for (c = 0; c < 3; c++) {
		sum[c] += vrgb[3 * (faces[i].first / 2 + j) + c];
	    }
	}
    }
    for (c = 0; c < 3; c++) calmMean[c] = n ? sum[c] / n : 0.0;

    for (i = 0; i < numFaces; i++) {
	int same = 1;

	if (!faces[i].smooth) continue;
	acc[0] = acc[1] = acc[2] = 0;
	for (j = 0; j < faces[i].n; j++) {
	    cornerColor(&faces[i], j, rgb);
	    if (j && memcmp(rgb, faces[i].rgb, 3) != 0) same = 0;
	    if (!j) memcpy(faces[i].rgb, rgb, 3);
	    for (c = 0; c < 3; c++) acc[c] += rgb[c];
	}
	faces[i].seam = faces[i].layer != LAYER_STANDING;
	if (same) {
	    faces[i].smooth = 0;
	    continue;
	}
	for (c = 0; c < 3; c++) {
	    faces[i].rgb[c] = (acc[c] + faces[i].n / 2) / faces[i].n;
	}
    }
}

/****************************************************************************
 * The replaced display calls.
 */

static void capPushMatrix(hwDisplay disp, hwFloat mat[4][4])
{
    depth++;
    if (depth < MAX_DEPTH) hwMatMult(matStack[depth], mat, matStack[depth-1]);
}

static void capPopMatrix(hwDisplay disp)
{
    if (depth > 0) depth--;
}

static void capSurfAttrs(hwDisplay disp, hwSurfaceType *surf)
{
    if (!(surf->flags & HW_SURF_UNCOLORED)) {
	curColor[0] = surf->color[0];
	curColor[1] = surf->color[1];
	curColor[2] = surf->color[2];
    }
    curTransp = surf->transp;
    curFlags = surf->flags;
}

static void capSetInvisibility(hwDisplay disp, hwInt32 incl, hwInt32 excl)
{
    invisIncl = (unsigned int)incl;
    invisExcl = (unsigned int)excl;
}

/* The client's rule: hidden when the surface's name set has any of the
 * included names and none of the excluded ones.
 */
static int capBoundsVisible(hwDisplay disp, hwSurfaceType *surf,
    hwFloat bbox[6], hwInt32 complexity)
{
    unsigned int v = (unsigned int)surf->visibility;

    if (!recording) return 0;
    if (surf->flags & HW_SURF_INVISIBLE) return 0;
    if ((invisIncl & v) && !(invisExcl & v)) return 0;
    return 1;
}

/* As big as can be, so groups pick their most detailed version */
static hwFloat capBoundsSize(hwDisplay disp, hwFloat bbox[6])
{
    return 99.999;
}

static void capDrawMesh(hwDisplay disp, hwFloat *data, hwInt32 flags,
    hwInt32 n, hwInt32 m)
{
    int wpv = hwCalcWPV(flags), i, j, idx[4];
    float *w;

    if (!recording || n < 2 || m < 2) return;
    w = toWorld(data, wpv, n * m);
    for (i = 0; i + 1 < n; i++) {
	for (j = 0; j + 1 < m; j++) {
	    idx[0] = (i+1)*m + j;
	    idx[1] = (i+1)*m + j + 1;
	    idx[2] = i*m + j + 1;
	    idx[3] = i*m + j;
	    keepPolygon(data, flags, wpv, w, idx, 4);
	}
    }
}

static void capDrawStrip(hwDisplay disp, hwFloat *data, hwInt32 flags,
    hwInt32 n)
{
    int wpv = hwCalcWPV(flags), i, idx[3];
    float *w;

    if (!recording || n < 3) return;
    w = toWorld(data, wpv, n);
    for (i = 2; i < n; i++) {
	idx[0] = i - 2;
	idx[1] = i - 1;
	idx[2] = i;
	keepPolygon(data, flags, wpv, w, idx, 3);
    }
}

static void capDrawPolygon(hwDisplay disp, hwFloat *data, hwInt32 flags,
    hwInt32 n)
{
    int wpv = hwCalcWPV(flags);
    float *w;

    if (!recording || n < 3) return;
    w = toWorld(data, wpv, n);
    keepPolygon(data, flags, wpv, w, NULL, n);
}

static void capDrawQuads(hwDisplay disp, hwFloat *data, hwInt32 flags,
    hwInt32 n)
{
    int wpv = hwCalcWPV(flags), i, idx[4];
    float *w;

    if (!recording || n < 1) return;
    w = toWorld(data, wpv, 4 * n);
    for (i = 0; i < n; i++) {
	idx[0] = 4*i;
	idx[1] = 4*i + 1;
	idx[2] = 4*i + 2;
	idx[3] = 4*i + 3;
	keepPolygon(data, flags, wpv, w, idx, 4);
    }
}

static void capDrawIndexedTriangles(hwDisplay disp, hwFloat *verts,
    hwInt32 numVerts, hwInt32 flags, hwInt32 *indexList, hwInt32 numTris)
{
    int wpv = hwCalcWPV(flags), i, k, idx[3];
    float *w;

    if (!recording || numTris < 1) return;
    w = toWorld(verts, wpv, indexList ? numVerts : 3 * numTris);
    for (i = 0; i < numTris; i++) {
	for (k = 0; k < 3; k++) {
	    idx[k] = indexList ? indexList[3*i + k] : 3*i + k;
	    if (idx[k] < 0 || (indexList && idx[k] >= numVerts)) break;
	}
	if (k == 3) keepPolygon(verts, flags, wpv, w, idx, 3);
    }
}

/* Lines; with move/draw flags, the last word of a vertex says draw */
static void capDrawPolyline(hwDisplay disp, hwFloat *data, hwInt32 flags,
    hwInt32 n)
{
    int wpv = hwCalcWPV(flags), i, start = 0;
    float *w;

    if (!recording || n < 2) return;
    w = toWorld(data, wpv, n);
    if (!(flags & HW_DATA_MD_FLAGS)) {
	keepLine(w, n);
	return;
    }
    for (i = 1; i <= n; i++) {
	if (i == n || data[wpv*(i+1) - 1] == 0.0) {
	    keepLine(w + 3*start, i - start);
	    start = i;
	}
    }
}

static void captureOn(hwDisplay disp)
{
    disp->pushMatrix = capPushMatrix;
    disp->popMatrix = capPopMatrix;
    disp->surfAttrs = capSurfAttrs;
    disp->setInvisibility = capSetInvisibility;
    disp->boundsVisible = capBoundsVisible;
    disp->boundsSize = capBoundsSize;
    disp->drawMesh = capDrawMesh;
    disp->drawStrip = capDrawStrip;
    disp->drawPolygon = capDrawPolygon;
    disp->drawQuads = capDrawQuads;
    disp->drawIndexedTriangles = capDrawIndexedTriangles;
    disp->drawPolyline = capDrawPolyline;
    hwIdentity(matStack[0]);
    depth = 0;
    recording = 1;
}

/****************************************************************************
 * Segments.  The server keeps each one only as the message it sends to
 * clients; read it back into HW objects, once, as a client does.
 */

static hwObject **segObjs;
static int *segNumObjs;
static int maxSegs;

static int gfxLeft;
static char *gfxNext;

static int gfxRead(void *buf, int size, int count, void *f)
{
    int want = size * count;

    if (want > gfxLeft) return 0;
    memcpy(buf, gfxNext, want);
    gfxLeft -= want;
    gfxNext += want;
    return count;
}

static int segmentObjects(struct HwObjCache *c, hwObject **objs)
{
    struct SrvGraphic *g = (struct SrvGraphic *)c->msg;
    int old = maxSegs, i;

    if (c->segnum < 0 || !g) return 0;
    if (c->segnum >= maxSegs) {
	segObjs = grow(segObjs, &maxSegs, c->segnum + 1, sizeof(hwObject *));
	segNumObjs = realloc(segNumObjs, maxSegs * sizeof(int));
	if (!segNumObjs) exit(1);
	for (i = old; i < maxSegs; i++) {
	    segObjs[i] = NULL;
	    segNumObjs[i] = -1;
	}
    }
    if (segNumObjs[c->segnum] < 0) {
	gfxLeft = g->MsgLength - SRV_GRAPHIC_SIZE(0);
	gfxNext = (char *)g->data;
	segNumObjs[c->segnum] = hwReadBinary(gfxRead, g, 0,
	    &segObjs[c->segnum]);
    }
    *objs = segObjs[c->segnum];
    return segNumObjs[c->segnum];
}

static void drawSegment(hwDisplay disp, int segnum, float xform[4][4],
    int level)
{
    struct HwObjCache *c = findHwSegment(segnum);
    hwObject *objs;
    int i, n;

    if (!c || level > 16) return;
    if (xform) capPushMatrix(disp, xform);
    if (c->segList) {
	for (i = 0; i < c->objListSize; i++) {
	    drawSegment(disp, c->segList[i], c->matList[i], level + 1);
	}
    }
    else {
	n = segmentObjects(c, &objs);
	for (i = 0; i < n; i++) {
	    if (objs[i]) objs[i]->draw(objs[i]);
	}
    }
    if (xform) capPopMatrix(disp);
}

/****************************************************************************
 * Scenes
 */

static int layerOf(DRIVE_OBJECT *obj)
{
    static const char *ground[] = { "ground", "hill", "mound", NULL };
    static const char *paint[] = {
	"road", "hillroad", "hillcrossroad", "railroad", "curve",
	"spline road", "parking lot", "grass", "lawn", "flat", "sidewalk",
	"ice", "pond", "oval", "oval light", "oval shadow", "shadow",
	"weed patch", NULL };
    const char *name = obj->idptr ? obj->idptr->lcname : "";
    int i;

    for (i = 0; ground[i]; i++) {
	if (strcmp(name, ground[i]) == 0) return LAYER_GROUND;
    }
    for (i = 0; paint[i]; i++) {
	if (strcmp(name, paint[i]) == 0) return LAYER_PAINT;
    }
    return LAYER_STANDING;
}

/* Grass, whose corner colors are random */
static int calmOf(DRIVE_OBJECT *obj)
{
    const char *name = obj->idptr ? obj->idptr->lcname : "";

    return strcmp(name, "ground") == 0 || strcmp(name, "hill") == 0;
}

static void setNameset(unsigned int bits)
{
    capSetInvisibility(NULL, ALL_INVISIBILITY_BITS, bits);
}

/* The frame the map shows: as the first quarter second of the server's
 * four second loop, with nothing exploding.
 */
#define MAP_NAMESET	(CAR_GUN_MASK | TIMED_NAMESET(0))

/* Moving objects, where they start: all of the tree, as
 * send_dynamic_objects() goes through it.
 */
static void drawDynamic(hwDisplay disp, DRIVE_OBJECT *obj)
{
    static hwSurfaceType surf;
    int n = 0;

    for (; obj; obj = obj->next) {
	if (obj->display_list != INVALID && obj->idptr
		&& (obj->idptr->flags & OBJECTCLASS_DYNAMIC)) {
	    if (obj->upd) {
		surf.color[0] = obj->upd->color[0];
		surf.color[1] = obj->upd->color[1];
		surf.color[2] = obj->upd->color[2];
		capSurfAttrs(disp, &surf);
		setNameset(obj->upd->invis_words > 0
		    ? obj->upd->invis[0] | MAP_NAMESET : MAP_NAMESET);
	    }
	    else {
		setNameset(MAP_NAMESET);
	    }
	    curLayer = layerOf(obj);
	    curCalm = calmOf(obj);
	    drawSegment(disp, obj->display_list, obj->xform, 0);
	}
	if (obj->child_list) drawDynamic(disp, obj->child_list);
	if (++n > 100000) break;	/* A loop in the list */
    }
}

static void drawScene(hwDisplay disp, SCENE *scene)
{
    DRIVE_OBJECT *obj;

    /* What create_scene_mongo_dl() puts into the scene's segment */
    setNameset(MAP_NAMESET);
    for (obj = scene->object_head; obj; obj = obj->next) {
	if (!obj->idptr || (obj->idptr->flags & OBJECTCLASS_DYNAMIC)) continue;
	if (obj->display_list == INVALID) continue;
	curLayer = layerOf(obj);
	curCalm = calmOf(obj);
	drawSegment(disp, obj->display_list, obj->xform, 0);
    }
    drawDynamic(disp, scene->object_head);
}

typedef struct {
    int x, z;
    const char *file;		/* The scene file's name, without the path */
    int piece;			/* Which piece of that file's scenes */
} Cell;

static Cell *cells;
static int numCells, maxCells;

static int cellOrder(const void *a, const void *b)
{
    const Cell *p = a, *q = b;

    if (p->z != q->z) return p->z - q->z;
    return p->x - q->x;
}

static const char *baseName(const char *path)
{
    const char *s, *b = path;

    if (!path) return "";
    for (s = path; *s; s++) {
	if (*s == '/' || *s == '\\') b = s + 1;
    }
    return b;
}

/* Split each file's scenes into pieces that touch side to side, so a file
 * whose scenes are far apart gets a label on each piece.
 */
static int findPieces(void)
{
    int i, j, k, pieces = 0, changed;

    for (i = 0; i < numCells; i++) cells[i].piece = -1;
    for (i = 0; i < numCells; i++) {
	if (cells[i].piece >= 0) continue;
	cells[i].piece = pieces;
	do {
	    changed = 0;
	    for (j = 0; j < numCells; j++) {
		if (cells[j].piece != pieces) continue;
		for (k = 0; k < numCells; k++) {
		    if (cells[k].piece >= 0) continue;
		    if (strcmp(cells[k].file, cells[j].file) != 0) continue;
		    if (abs(cells[k].x - cells[j].x)
			    + abs(cells[k].z - cells[j].z) != 1) continue;
		    cells[k].piece = pieces;
		    changed = 1;
		}
	    }
	} while (changed);
	pieces++;
    }
    return pieces;
}

/****************************************************************************
 * Output.  The whole file is made in memory, then written.
 */

typedef struct {
    char *s;
    size_t len, max;
} Buf;

static void bufAdd(Buf *b, const char *s, size_t n)
{
    if (b->len + n + 1 > b->max) {
	size_t m = b->max ? b->max : 65536;

	while (b->len + n + 1 > m) m *= 2;
	b->s = realloc(b->s, m);
	if (!b->s) {
	    fprintf(stderr, "Map: out of memory\n");
	    exit(1);
	}
	b->max = m;
    }
    memcpy(b->s + b->len, s, n);
    b->len += n;
    b->s[b->len] = '\0';
}

static void bufStr(Buf *b, const char *s)
{
    bufAdd(b, s, strlen(s));
}

static void bufPrintf(Buf *b, const char *fmt, ...)
{
    char tmp[1024];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n >= (int)sizeof(tmp)) n = sizeof(tmp) - 1;
    bufAdd(b, tmp, n);
}

/* An integer and a separator, faster than printf for millions of them */
static void bufInt(Buf *b, long v, char sep)
{
    char tmp[24], *p = tmp + sizeof(tmp);
    unsigned long u = v < 0 ? -(unsigned long)v : (unsigned long)v;

    *--p = sep;
    do {
	*--p = '0' + (char)(u % 10);
	u /= 10;
    } while (u);
    if (v < 0) *--p = '-';
    bufAdd(b, p, tmp + sizeof(tmp) - p);
}

static long units(float ft)
{
    return (long)floor(ft * UNITS_PER_FT + 0.5);
}

/* A color, 0-255 per channel, as PDF wants it: 0 to 1, as short as can be */
static void bufColor(Buf *b, const unsigned char *rgb, const char *op)
{
    char tmp[8];
    int i, v, n;

    for (i = 0; i < 3; i++) {
	v = (rgb[i] * 1000 + 127) / 255;
	if (v >= 1000) bufStr(b, "1 ");
	else if (v == 0) bufStr(b, "0 ");
	else {
	    sprintf(tmp, ".%03d", v);	/* 50 is .050, then .05 */
	    for (n = 4; tmp[n - 1] == '0'; n--) ;
	    tmp[n++] = ' ';
	    tmp[n] = '\0';
	    bufStr(b, tmp);
	}
    }
    bufStr(b, op);
}

/* Helvetica's widths, per 1000, from space to tilde */
static const short helvWidth[95] = {
    278, 278, 355, 556, 556, 889, 667, 191, 333, 333, 389, 584, 278, 333,
    278, 278, 556, 556, 556, 556, 556, 556, 556, 556, 556, 556, 278, 278,
    584, 584, 584, 556, 1015, 667, 667, 722, 722, 667, 611, 778, 722, 278,
    500, 667, 556, 833, 722, 778, 667, 778, 722, 667, 611, 722, 667, 944,
    667, 667, 611, 278, 278, 278, 469, 556, 333, 556, 556, 500, 556, 556,
    278, 556, 556, 222, 222, 500, 222, 833, 556, 556, 556, 556, 333, 500,
    278, 556, 500, 722, 500, 500, 500, 334, 260, 334, 584
};

static double textWidth(const char *s, double size)
{
    double w = 0.0;

    for (; *s; s++) {
	unsigned char c = (unsigned char)*s;

	w += (c >= 32 && c <= 126) ? helvWidth[c - 32] : 556;
    }
    return w * size / 1000.0;
}

/* Text for inside a PDF string, or SVG text, made safe */
static void bufPdfText(Buf *b, const char *s)
{
    char c[2] = { 0, 0 };

    bufStr(b, "(");
    for (; *s; s++) {
	if (*s == '(' || *s == ')' || *s == '\\') bufStr(b, "\\");
	c[0] = (*s >= 32 && *s <= 126) ? *s : '?';
	bufStr(b, c);
    }
    bufStr(b, ")");
}

static void bufXmlText(Buf *b, const char *s)
{
    char c[2] = { 0, 0 };

    for (; *s; s++) {
	if (*s == '<') bufStr(b, "&lt;");
	else if (*s == '>') bufStr(b, "&gt;");
	else if (*s == '&') bufStr(b, "&amp;");
	else {
	    c[0] = (*s >= 32 && *s <= 126) ? *s : '?';
	    bufStr(b, c);
	}
    }
}

static int faceOrder(const void *a, const void *b)
{
    const Face *p = a, *q = b;

    if (p->layer != q->layer) return p->layer - q->layer;
    if (p->key < q->key) return -1;
    if (p->key > q->key) return 1;
    return p->seq - q->seq;
}

/****************************************************************************
 * Deflate (RFC 1951) with its fixed codes, in a zlib (RFC 1950) wrapper.
 * Small, and enough to shrink a PDF's paths several times over; the
 * Windows build has no zlib to link with.
 */

typedef struct {
    Buf *out;
    unsigned long bits;
    int nbits;
} Bits;

static void putBits(Bits *b, unsigned long v, int n)
{
    char c;

    b->bits |= v << b->nbits;
    b->nbits += n;
    while (b->nbits >= 8) {
	c = (char)(b->bits & 0xff);
	bufAdd(b->out, &c, 1);
	b->bits >>= 8;
	b->nbits -= 8;
    }
}

/* Huffman codes go out first bit first */
static void putCode(Bits *b, unsigned code, int len)
{
    unsigned r = 0;
    int i;

    for (i = 0; i < len; i++) {
	r = (r << 1) | (code & 1);
	code >>= 1;
    }
    putBits(b, r, len);
}

static void putSymbol(Bits *b, int sym)
{
    if (sym < 144) putCode(b, 0x30 + sym, 8);
    else if (sym < 256) putCode(b, 0x190 + sym - 144, 9);
    else if (sym < 280) putCode(b, sym - 256, 7);
    else putCode(b, 0xc0 + sym - 280, 8);
}

static const unsigned short lenBase[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51,
    59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const unsigned char lenExtra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4,
    5, 5, 5, 5, 0 };
static const unsigned short distBase[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385,
    513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385,
    24577 };
static const unsigned char distExtra[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10,
    10, 11, 11, 12, 12, 13, 13 };

static void putMatch(Bits *b, int len, int dist)
{
    int i = 28, j = 29;

    while (lenBase[i] > len) i--;
    putSymbol(b, 257 + i);
    putBits(b, len - lenBase[i], lenExtra[i]);
    while (distBase[j] > dist) j--;
    putCode(b, j, 5);
    putBits(b, dist - distBase[j], distExtra[j]);
}

#define WINDOW		32768
#define HASH_BITS	15
#define MAX_CHAIN	48

static void mapDeflate(const unsigned char *in, size_t n, Buf *out)
{
    static int head[1 << HASH_BITS], prev[WINDOW];
    unsigned long a = 1, s2 = 0;
    size_t i, k;
    Bits b;
    char hdr[2] = { 0x78, 0x01 }, adler[4];

    bufAdd(out, hdr, 2);
    b.out = out;
    b.bits = 0;
    b.nbits = 0;
    putBits(&b, 1, 1);		/* The last block */
    putBits(&b, 1, 2);		/* Fixed codes */

    for (k = 0; k < (1 << HASH_BITS); k++) head[k] = -1;

#define HASH(p)	((((p)[0] << 10) ^ ((p)[1] << 5) ^ (p)[2]) & ((1 << HASH_BITS) - 1))
#define INSERT(pos) do { \
	    if ((pos) + 3 <= n) { \
		int h_ = HASH(in + (pos)); \
		prev[(pos) & (WINDOW - 1)] = head[h_]; \
		head[h_] = (int)(pos); \
	    } \
	} while (0)

    for (i = 0; i < n; ) {
	int best = 0, bestDist = 0, chain = 0, cand;

	if (i + 3 <= n) {
	    size_t most = n - i < 258 ? n - i : 258;

	    cand = head[HASH(in + i)];
	    while (cand >= 0 && i - cand <= WINDOW - 1 && chain++ < MAX_CHAIN) {
		const unsigned char *p = in + cand, *q = in + i;
		int l = 0;

		if (p[best] == q[best]) {
		    while (l < (int)most && p[l] == q[l]) l++;
		    if (l > best) {
			best = l;
			bestDist = (int)(i - cand);
			if (l == (int)most) break;
		    }
		}
		cand = prev[cand & (WINDOW - 1)];
	    }
	}
	if (best >= 3) {
	    putMatch(&b, best, bestDist);
	    for (k = 0; k < (size_t)best; k++) INSERT(i + k);
	    i += best;
	}
	else {
	    putSymbol(&b, in[i]);
	    INSERT(i);
	    i++;
	}
    }
    putSymbol(&b, 256);		/* End of block */
    if (b.nbits) putBits(&b, 0, 8 - b.nbits);

#undef HASH
#undef INSERT

    for (i = 0; i < n; ) {
	size_t end = i + 5552 < n ? i + 5552 : n;

	for (; i < end; i++) {
	    a += in[i];
	    s2 += a;
	}
	a %= 65521;
	s2 %= 65521;
    }
    adler[0] = (char)(s2 >> 8);
    adler[1] = (char)s2;
    adler[2] = (char)(a >> 8);
    adler[3] = (char)a;
    bufAdd(out, adler, 4);
}

/****************************************************************************
 * The page
 */

typedef struct {
    int x0, z0, x1, z1;		/* Scenes it covers */
    double minX, minZ;		/* World feet at the map's lower left */
    double width, height;	/* Page, in points */
    double scale;		/* Points per foot */
    int scenes, files, pieces;
} Page;

static void placePage(Page *pg)
{
    int i;

    pg->x0 = pg->x1 = cells[0].x;
    pg->z0 = pg->z1 = cells[0].z;
    for (i = 1; i < numCells; i++) {
	if (cells[i].x < pg->x0) pg->x0 = cells[i].x;
	if (cells[i].x > pg->x1) pg->x1 = cells[i].x;
	if (cells[i].z < pg->z0) pg->z0 = cells[i].z;
	if (cells[i].z > pg->z1) pg->z1 = cells[i].z;
    }
    pg->scale = PT_PER_FT;
    pg->minX = (pg->x0 - 0.5) * SCENE_SIZE;
    pg->minZ = (pg->z0 - 0.5) * SCENE_SIZE;
    pg->width = (pg->x1 - pg->x0 + 1) * SCENE_SIZE * pg->scale + 2 * MARGIN;
    pg->height = (pg->z1 - pg->z0 + 1) * SCENE_SIZE * pg->scale + 2 * MARGIN
	+ TITLE_SPACE;
}

/* Page points for world feet */
#define PAGE_X(pg, x)	(MARGIN + ((x) - (pg)->minX) * (pg)->scale)
#define PAGE_Y(pg, z)	(MARGIN + ((z) - (pg)->minZ) * (pg)->scale)

typedef struct {
    double x, y;		/* Page points */
    const char *text;
} Label;

static Label *labels;
static int numLabels;

#define LABEL_PIECE	4		/* Scenes: a piece this big is labeled */

/* A label in the middle of each file's biggest piece of scenes, and of any
 * other piece that is big too.  The highway, cut up by the scenes it goes
 * through, gets one label, not one in every gap.
 */
static void placeLabels(Page *pg)
{
    int p, q, i, *size, *first;
    double sx, sz;

    labels = calloc(pg->pieces ? pg->pieces : 1, sizeof(Label));
    size = calloc(pg->pieces ? pg->pieces : 1, sizeof(int));
    first = calloc(pg->pieces ? pg->pieces : 1, sizeof(int));
    if (!labels || !size || !first) exit(1);
    for (i = numCells - 1; i >= 0; i--) {
	size[cells[i].piece]++;
	first[cells[i].piece] = i;
    }
    numLabels = 0;
    for (p = 0; p < pg->pieces; p++) {
	if (!size[p]) continue;
	if (size[p] < LABEL_PIECE) {
	    /* Only if no piece of the same file is bigger, or as big and
	     * earlier.
	     */
	    for (q = 0; q < pg->pieces; q++) {
		if (q == p || !size[q]) continue;
		if (strcmp(cells[first[q]].file, cells[first[p]].file) != 0)
		    continue;
		if (size[q] > size[p] || (size[q] == size[p] && q < p)) break;
	    }
	    if (q < pg->pieces) continue;
	}
	sx = sz = 0.0;
	for (i = 0; i < numCells; i++) {
	    if (cells[i].piece != p) continue;
	    sx += cells[i].x;
	    sz += cells[i].z;
	}
	labels[numLabels].text = cells[first[p]].file;
	labels[numLabels].x = PAGE_X(pg, sx / size[p] * SCENE_SIZE);
	labels[numLabels].y = PAGE_Y(pg, sz / size[p] * SCENE_SIZE);
	numLabels++;
    }
    free(size);
    free(first);
}

static void subtitle(Page *pg, char *s, size_t n)
{
    snprintf(s, n, "%d scenes from %d scene files.  One scene, 2000 ft, "
	"to the inch (1:24,000).  North is up.  Grey squares are scenes "
	"made up at random, different in each game.", pg->scenes, pg->files);
}

#define LABEL_SIZE	12.0
#define BAR_SCENES	5		/* Scale bar: 10,000 ft */

/* Smooth faces go into PDF shadings (type 4: triangles with a color at each
 * corner), one for each run of them in drawing order.  Corners are 32 bit
 * fractions of the range below, in the same tenths of a foot as paths.
 */
static Buf *shadings;
static int numShadings, maxShadings;
static double shadeMin[2], shadeMax[2];

static void shadeCorner(Buf *b, const float *p, const unsigned char *rgb)
{
    unsigned char v[12];
    double t;
    unsigned long u;
    int i, k;

    v[0] = 0;			/* Flag: each triangle on its own */
    for (k = 0; k < 2; k++) {
	t = (units(p[k]) - shadeMin[k]) / (shadeMax[k] - shadeMin[k]);
	if (t < 0.0) t = 0.0;
	if (t > 1.0) t = 1.0;
	u = (unsigned long)(t * 4294967295.0 + 0.5);
	for (i = 0; i < 4; i++) v[1 + 4*k + i] = (unsigned char)(u >> (24 - 8*i));
    }
    v[9] = rgb[0];
    v[10] = rgb[1];
    v[11] = rgb[2];
    bufAdd(b, (const char *)v, 12);
}

/* A smooth face, as a fan of triangles */
static void shadeFace(Buf *b, const Face *f)
{
    const float *p = pts + f->first;
    unsigned char c0[3], c1[3], c2[3];
    int t;

    cornerColor(f, 0, c0);
    cornerColor(f, 1, c2);
    for (t = 1; t + 1 < f->n; t++) {
	memcpy(c1, c2, 3);
	cornerColor(f, t + 1, c2);
	shadeCorner(b, p, c0);
	shadeCorner(b, p + 2*t, c1);
	shadeCorner(b, p + 2*(t + 1), c2);
    }
}

static void pdfPage(Page *pg, Buf *c, int *alphaUsed)
{
    double s = pg->scale / UNITS_PER_FT, bx, by, w;
    char text[256];
    int i, j, inRun = 0, runLen = 0, inShade = 0, x, z;
    unsigned char rgb[3] = { 0, 0, 0 }, alpha = 255;
    int kind = -1;

    /* A scene's width past the map each way: some things stick out */
    shadeMin[0] = units(pg->minX - SCENE_SIZE);
    shadeMin[1] = units(pg->minZ - SCENE_SIZE);
    shadeMax[0] = units(pg->minX + (pg->x1 - pg->x0 + 2) * SCENE_SIZE);
    shadeMax[1] = units(pg->minZ + (pg->z1 - pg->z0 + 2) * SCENE_SIZE);

    /* Paper, and the scene grid where no scene is */
    bufStr(c, ".94 .94 .92 rg ");
    bufPrintf(c, "0 0 %.2f %.2f re f\n", pg->width, pg->height);
    bufStr(c, ".82 .83 .8 rg ");
    bufPrintf(c, "%.2f %.2f %.2f %.2f re f\n", MARGIN, MARGIN,
	pg->width - 2 * MARGIN, pg->height - 2 * MARGIN - TITLE_SPACE);
    bufStr(c, ".74 .75 .72 RG .5 w\n");
    for (x = pg->x0; x <= pg->x1 + 1; x++) {
	bufPrintf(c, "%.2f %.2f m %.2f %.2f l\n",
	    PAGE_X(pg, (x - 0.5) * SCENE_SIZE), MARGIN,
	    PAGE_X(pg, (x - 0.5) * SCENE_SIZE),
	    pg->height - MARGIN - TITLE_SPACE);
    }
    for (z = pg->z0; z <= pg->z1 + 1; z++) {
	bufPrintf(c, "%.2f %.2f m %.2f %.2f l\n",
	    MARGIN, PAGE_Y(pg, (z - 0.5) * SCENE_SIZE),
	    pg->width - MARGIN, PAGE_Y(pg, (z - 0.5) * SCENE_SIZE));
    }
    bufStr(c, "S\n");

    /* The world, in tenths of a foot */
    bufStr(c, "q\n");
    bufPrintf(c, "%.2f %.2f %.2f %.2f re W n\n", MARGIN, MARGIN,
	pg->width - 2 * MARGIN, pg->height - 2 * MARGIN - TITLE_SPACE);
    bufPrintf(c, "%.6f 0 0 %.6f %.4f %.4f cm\n", s, s,
	MARGIN - pg->minX * pg->scale, MARGIN - pg->minZ * pg->scale);
    bufStr(c, "0 w 1 j\n");
    for (i = 0; i < numFaces; i++) {
	Face *f = &faces[i];
	float *p = pts + f->first;

	if (inRun && (f->kind != kind || f->alpha != alpha || f->smooth
		|| memcmp(f->rgb, rgb, 3) != 0 || runLen >= RUN_LIMIT)) {
	    bufStr(c, kind == FACE_FILL ? "f\n" : "S\n");
	    inRun = 0;
	}
	if (f->smooth) {
	    if (inShade && f->alpha != alpha) inShade = 0;
	    if (!inShade) {
		if (f->alpha != alpha) {
		    bufPrintf(c, "/A%d gs\n", f->alpha >> 4);
		    alphaUsed[f->alpha >> 4] = 1;
		    alpha = f->alpha;
		}
		shadings = grow(shadings, &maxShadings, numShadings + 1,
		    sizeof(Buf));
		memset(&shadings[numShadings], 0, sizeof(Buf));
		bufPrintf(c, "/Sh%d sh\n", numShadings++);
		inShade = 1;
	    }
	    shadeFace(&shadings[numShadings - 1], f);
	    continue;
	}
	inShade = 0;
	if (!inRun) {
	    if (f->alpha != alpha) {
		bufPrintf(c, "/A%d gs\n", f->alpha >> 4);
		alphaUsed[f->alpha >> 4] = 1;
		alpha = f->alpha;
	    }
	    if (f->kind != kind || memcmp(f->rgb, rgb, 3) != 0) {
		bufColor(c, f->rgb, f->kind == FACE_FILL ? "rg\n" : "RG\n");
	    }
	    kind = f->kind;
	    memcpy(rgb, f->rgb, 3);
	    inRun = 1;
	    runLen = 0;
	}
	for (j = 0; j < f->n; j++) {
	    bufInt(c, units(p[2*j]), ' ');
	    bufInt(c, units(p[2*j + 1]), ' ');
	    bufStr(c, j ? "l\n" : "m\n");
	}
	runLen++;
    }
    if (inRun) bufStr(c, kind == FACE_FILL ? "f\n" : "S\n");
    bufStr(c, "Q\n");

    /* Frame */
    bufStr(c, ".3 .3 .3 RG .75 w ");
    bufPrintf(c, "%.2f %.2f %.2f %.2f re S\n", MARGIN, MARGIN,
	pg->width - 2 * MARGIN, pg->height - 2 * MARGIN - TITLE_SPACE);

    /* Scene file names, dark on a white halo */
    for (j = 0; j < 2; j++) {
	bufStr(c, j ? "0 Tr .1 .1 .1 rg\n" : "1 Tr 1 1 1 RG 2.5 w 1 j\n");
	for (i = 0; i < numLabels; i++) {
	    w = textWidth(labels[i].text, LABEL_SIZE);
	    bufPrintf(c, "BT /F1 %.1f Tf %.2f %.2f Td ", LABEL_SIZE,
		labels[i].x - w / 2, labels[i].y - LABEL_SIZE * 0.35);
	    bufPdfText(c, labels[i].text);
	    bufStr(c, " Tj ET\n");
	}
    }

    /* Title */
    by = pg->height - MARGIN - 6;
    bufStr(c, ".1 .1 .1 rg\n");
    bufPrintf(c, "BT /F2 18 Tf %.2f %.2f Td (DRIVE world map) Tj ET\n",
	MARGIN, by);
    subtitle(pg, text, sizeof(text));
    bufPrintf(c, "BT /F1 9 Tf %.2f %.2f Td ", MARGIN, by - 16);
    bufPdfText(c, text);
    bufStr(c, " Tj ET\n");

    /* Scale bar, under the map on the left */
    bx = MARGIN;
    by = MARGIN - 24;
    w = SCENE_SIZE * pg->scale;
    for (i = 0; i < BAR_SCENES; i++) {
	bufStr(c, (i & 1) ? "1 1 1 rg " : ".1 .1 .1 rg ");
	bufPrintf(c, "%.2f %.2f %.2f 5 re f\n", bx + i * w, by, w);
    }
    bufStr(c, ".1 .1 .1 RG .5 w ");
    bufPrintf(c, "%.2f %.2f %.2f 5 re S\n", bx, by, BAR_SCENES * w);
    for (i = 0; i <= BAR_SCENES; i++) {
	sprintf(text, i == BAR_SCENES ? "%d ft" : "%d",
	    (int)(i * SCENE_SIZE));
	bufPrintf(c, "BT /F1 8 Tf %.2f %.2f Td ",
	    bx + i * w - (i ? textWidth(text, 8.0) / 2 : 0), by - 11);
	bufPdfText(c, text);
	bufStr(c, " Tj ET\n");
    }

    /* North arrow, under the map on the right */
    bx = pg->width - MARGIN - 10;
    by = MARGIN - 36;
    bufStr(c, ".1 .1 .1 rg ");
    bufPrintf(c, "%.2f %.2f m %.2f %.2f l %.2f %.2f l %.2f %.2f l f\n",
	bx, by + 26, bx - 7, by, bx, by + 6, bx + 7, by);
    bufPrintf(c, "BT /F2 10 Tf %.2f %.2f Td (N) Tj ET\n", bx - 20, by + 8);
}

static int writePdf(Page *pg, FILE *fp, size_t *rawSize)
{
    Buf c = { 0 }, z = { 0 };
    long *offs;
    int alphaUsed[16], i, obj = 0;
    char date[32];
    time_t now = time(NULL);

    memset(alphaUsed, 0, sizeof(alphaUsed));
    pdfPage(pg, &c, alphaUsed);
    *rawSize = c.len;
    mapDeflate((unsigned char *)c.s, c.len, &z);
    free(c.s);

    /* Objects 1 to 7, then the shadings */
    offs = malloc((8 + numShadings) * sizeof(long));
    if (!offs) return 0;

    strftime(date, sizeof(date), "%Y%m%d%H%M%SZ", gmtime(&now));

    fputs("%PDF-1.4\n%\342\343\317\323\n", fp);
#define NEWOBJ() (offs[++obj] = ftell(fp), fprintf(fp, "%d 0 obj\n", obj))
    NEWOBJ();
    fputs("<< /Type /Catalog /Pages 2 0 R >>\nendobj\n", fp);
    NEWOBJ();
    fputs("<< /Type /Pages /Kids [3 0 R] /Count 1 >>\nendobj\n", fp);
    NEWOBJ();
    fprintf(fp, "<< /Type /Page /Parent 2 0 R "
	"/MediaBox [0 0 %.2f %.2f] /Contents 4 0 R\n"
	"/Resources << /Font << /F1 5 0 R /F2 6 0 R >>\n/ExtGState <<",
	pg->width, pg->height);
    for (i = 0; i < 16; i++) {
	if (alphaUsed[i]) {
	    double a = (i == 15) ? 1.0 : (i * 16 + 8) / 255.0;

	    fprintf(fp, " /A%d << /ca %.3f /CA %.3f >>", i, a, a);
	}
    }
    fputs(" >>\n/Shading <<", fp);
    for (i = 0; i < numShadings; i++) fprintf(fp, " /Sh%d %d 0 R", i, 8 + i);
    fputs(" >> >> >>\nendobj\n", fp);
    NEWOBJ();
    fprintf(fp, "<< /Length %lu /Filter /FlateDecode >>\nstream\n",
	(unsigned long)z.len);
    fwrite(z.s, 1, z.len, fp);
    fputs("\nendstream\nendobj\n", fp);
    NEWOBJ();
    fputs("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica "
	"/Encoding /WinAnsiEncoding >>\nendobj\n", fp);
    NEWOBJ();
    fputs("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica-Bold "
	"/Encoding /WinAnsiEncoding >>\nendobj\n", fp);
    NEWOBJ();
    fprintf(fp, "<< /Title (DRIVE world map) /Creator (drive_server -map)"
	" /CreationDate (D:%s) >>\nendobj\n", date);
    for (i = 0; i < numShadings; i++) {
	z.len = 0;
	*rawSize += shadings[i].len;
	mapDeflate((unsigned char *)shadings[i].s, shadings[i].len, &z);
	free(shadings[i].s);
	NEWOBJ();
	fprintf(fp, "<< /ShadingType 4 /ColorSpace /DeviceRGB "
	    "/BitsPerCoordinate 32 /BitsPerComponent 8 /BitsPerFlag 8\n"
	    "/Decode [%.0f %.0f %.0f %.0f 0 1 0 1 0 1]\n"
	    "/Length %lu /Filter /FlateDecode >>\nstream\n",
	    shadeMin[0], shadeMax[0], shadeMin[1], shadeMax[1],
	    (unsigned long)z.len);
	fwrite(z.s, 1, z.len, fp);
	fputs("\nendstream\nendobj\n", fp);
    }
    free(z.s);
#undef NEWOBJ

    offs[0] = ftell(fp);
    fprintf(fp, "xref\n0 %d\n0000000000 65535 f \n", obj + 1);
    for (i = 1; i <= obj; i++) fprintf(fp, "%010ld 00000 n \n", offs[i]);
    fprintf(fp, "trailer\n<< /Size %d /Root 1 0 R /Info 7 0 R >>\n"
	"startxref\n%ld\n%%%%EOF\n", obj + 1, offs[0]);
    free(offs);
    return !ferror(fp);
}

static void svgColor(Buf *b, const unsigned char *rgb)
{
    bufPrintf(b, "#%02x%02x%02x", rgb[0], rgb[1], rgb[2]);
}

static int writeSvg(Page *pg, FILE *fp, size_t *rawSize)
{
    Buf c = { 0 };
    double bx, by, w, mapH = pg->height - 2 * MARGIN - TITLE_SPACE;
    char text[256];
    int i, j, x, z, inRun = 0, runLen = 0, kind = -1, seam = 0, ok;
    unsigned char rgb[3] = { 0, 0, 0 }, alpha = 255;
    long px, pz, qx, qz;

    bufPrintf(&c, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
	"<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"%.2fpt\" "
	"height=\"%.2fpt\" viewBox=\"0 0 %.2f %.2f\" "
	"font-family=\"Helvetica, Arial, sans-serif\">\n"
	"<title>DRIVE world map</title>\n",
	pg->width, pg->height, pg->width, pg->height);
    bufPrintf(&c, "<rect width=\"%.2f\" height=\"%.2f\" fill=\"#f0f0eb\"/>\n",
	pg->width, pg->height);
    bufPrintf(&c, "<rect x=\"%.2f\" y=\"%.2f\" width=\"%.2f\" height=\"%.2f\""
	" fill=\"#d1d4cc\"/>\n", MARGIN, MARGIN + TITLE_SPACE,
	pg->width - 2 * MARGIN, mapH);

    /* SVG counts down from the top: world Z up is page Y down */
    bufPrintf(&c, "<g transform=\"matrix(%.6f 0 0 %.6f %.4f %.4f)\">\n",
	pg->scale / UNITS_PER_FT, -pg->scale / UNITS_PER_FT,
	MARGIN - pg->minX * pg->scale,
	MARGIN + TITLE_SPACE + mapH + pg->minZ * pg->scale);
    bufStr(&c, "<path fill=\"none\" stroke=\"#bdbfb8\" stroke-width=\"0.5\" "
	"vector-effect=\"non-scaling-stroke\" d=\"");
    for (x = pg->x0; x <= pg->x1 + 1; x++) {
	bufPrintf(&c, "M%ld %ldV%ld", units((x - 0.5) * SCENE_SIZE),
	    units((pg->z0 - 0.5) * SCENE_SIZE),
	    units((pg->z1 + 0.5) * SCENE_SIZE));
    }
    for (z = pg->z0; z <= pg->z1 + 1; z++) {
	bufPrintf(&c, "M%ld %ldH%ld", units((pg->x0 - 0.5) * SCENE_SIZE),
	    units((z - 0.5) * SCENE_SIZE),
	    units((pg->x1 + 0.5) * SCENE_SIZE));
    }
    bufStr(&c, "\"/>\n");

    /* One path per run of faces of one color, relative moves inside */
    for (i = 0; i < numFaces; i++) {
	Face *f = &faces[i];
	float *p = pts + f->first;

	if (inRun && (f->kind != kind || f->alpha != alpha
		|| f->seam != seam
		|| memcmp(f->rgb, rgb, 3) != 0 || runLen >= RUN_LIMIT)) {
	    bufStr(&c, "\"/>\n");
	    inRun = 0;
	}
	if (!inRun) {
	    kind = f->kind;
	    alpha = f->alpha;
	    seam = f->seam;
	    memcpy(rgb, f->rgb, 3);
	    if (kind == FACE_FILL) {
		bufStr(&c, "<path fill=\"");
		svgColor(&c, rgb);
		if (seam) {
		    /* Shaded smoothly in a PDF; here a hairline of its own
		     * color hides the gaps a viewer leaves between faces.
		     */
		    bufStr(&c, "\" stroke=\"");
		    svgColor(&c, rgb);
		    bufStr(&c, "\" stroke-width=\"0.5\" "
			"vector-effect=\"non-scaling-stroke\" "
			"stroke-linejoin=\"round");
		}
	    }
	    else {
		bufStr(&c, "<path fill=\"none\" stroke-width=\"0.5\" "
		    "vector-effect=\"non-scaling-stroke\" stroke=\"");
		svgColor(&c, rgb);
	    }
	    if (alpha != 255) bufPrintf(&c, "\" opacity=\"%.3f", alpha / 255.0);
	    bufStr(&c, "\" d=\"");
	    inRun = 1;
	    runLen = 0;
	}
	px = units(p[0]);
	pz = units(p[1]);
	bufStr(&c, "M");
	bufInt(&c, px, ' ');
	bufInt(&c, pz, 'l');
	for (j = 1; j < f->n; j++) {
	    qx = units(p[2*j]);
	    qz = units(p[2*j + 1]);
	    bufInt(&c, qx - px, ' ');
	    bufInt(&c, qz - pz, ' ');
	    px = qx;
	    pz = qz;
	}
	c.s[--c.len] = '\0';
	if (kind == FACE_FILL) bufStr(&c, "z");
	runLen++;
    }
    if (inRun) bufStr(&c, "\"/>\n");
    bufStr(&c, "</g>\n");

    bufPrintf(&c, "<rect x=\"%.2f\" y=\"%.2f\" width=\"%.2f\" height=\"%.2f\""
	" fill=\"none\" stroke=\"#4d4d4d\" stroke-width=\"0.75\"/>\n",
	MARGIN, MARGIN + TITLE_SPACE, pg->width - 2 * MARGIN, mapH);

    bufPrintf(&c, "<g font-size=\"%.1f\" text-anchor=\"middle\" "
	"fill=\"#1a1a1a\" stroke=\"#fff\" stroke-width=\"2.5\" "
	"stroke-linejoin=\"round\" paint-order=\"stroke\">\n", LABEL_SIZE);
    for (i = 0; i < numLabels; i++) {
	bufPrintf(&c, "<text x=\"%.2f\" y=\"%.2f\">", labels[i].x,
	    pg->height - labels[i].y + LABEL_SIZE * 0.35);
	bufXmlText(&c, labels[i].text);
	bufStr(&c, "</text>\n");
    }
    bufStr(&c, "</g>\n");

    bufPrintf(&c, "<text x=\"%.2f\" y=\"%.2f\" font-size=\"18\" "
	"font-weight=\"bold\" fill=\"#1a1a1a\">DRIVE world map</text>\n",
	MARGIN, MARGIN + 6.0);
    subtitle(pg, text, sizeof(text));
    bufPrintf(&c, "<text x=\"%.2f\" y=\"%.2f\" font-size=\"9\" "
	"fill=\"#1a1a1a\">", MARGIN, MARGIN + 22.0);
    bufXmlText(&c, text);
    bufStr(&c, "</text>\n");

    bx = MARGIN;
    by = pg->height - MARGIN + 24 - 5;
    w = SCENE_SIZE * pg->scale;
    for (i = 0; i < BAR_SCENES; i++) {
	bufPrintf(&c, "<rect x=\"%.2f\" y=\"%.2f\" width=\"%.2f\" height=\"5\""
	    " fill=\"%s\"/>\n", bx + i * w, by, w, (i & 1) ? "#fff" : "#1a1a1a");
    }
    bufPrintf(&c, "<rect x=\"%.2f\" y=\"%.2f\" width=\"%.2f\" height=\"5\""
	" fill=\"none\" stroke=\"#1a1a1a\" stroke-width=\"0.5\"/>\n",
	bx, by, BAR_SCENES * w);
    for (i = 0; i <= BAR_SCENES; i++) {
	bufPrintf(&c, "<text x=\"%.2f\" y=\"%.2f\" font-size=\"8\" "
	    "fill=\"#1a1a1a\" text-anchor=\"%s\">%d%s</text>\n",
	    bx + i * w, by + 5 + 11, i ? "middle" : "start",
	    (int)(i * SCENE_SIZE), i == BAR_SCENES ? " ft" : "");
    }

    bx = pg->width - MARGIN - 10;
    by = pg->height - MARGIN + 36;
    bufPrintf(&c, "<path fill=\"#1a1a1a\" d=\"M%.2f %.2fL%.2f %.2fL%.2f %.2f"
	"L%.2f %.2fz\"/>\n", bx, by - 26, bx - 7, by, bx, by - 6, bx + 7, by);
    bufPrintf(&c, "<text x=\"%.2f\" y=\"%.2f\" font-size=\"10\" "
	"font-weight=\"bold\" fill=\"#1a1a1a\">N</text>\n", bx - 20, by - 8);
    bufStr(&c, "</svg>\n");

    *rawSize = c.len;
    ok = fwrite(c.s, 1, c.len, fp) == c.len;
    free(c.s);
    return ok;
}

/* path, if it is relative, made to still mean the same file after a
 * chdir(): full, or path itself if that does not fit in n.
 */
static const char *fullPath(const char *path, char *full, size_t n)
{
    char here[MAXPATHLEN + 1];

#ifdef WIN32
    if (path[0] == '/' || path[0] == '\\' || (path[0] && path[1] == ':'))
	return path;
#else
    if (path[0] == '/') return path;
#endif
    if (!getcwd(here, sizeof(here)) || strlen(here) + strlen(path) + 2 > n)
	return path;
    sprintf(full, "%s/%s", here, path);
    return full;
}

/****************************************************************************
 * mapExport
 *
 *	Draw every scene the scene files define into path, a .pdf or .svg
 *	file.  Call after read_scenefiles(), with the server's HW display,
 *	which this takes over.  Changes to the DRIVE folder.  Returns 1 if
 *	the file was written.
 */
int mapExport(
    hwDisplay disp,
    const char *path)
{
    Page pg;
    SCENE *scene;
    FILE *fp;
    char full[MAXPATHLEN + 1];
    const char *file;
    const char *ext = strrchr(path, '.');
    int svg = ext && (strcmp(ext, ".svg") == 0 || strcmp(ext, ".SVG") == 0);
    int i, j, ok;
    size_t raw;
    long size;

    if (!ext || (!svg && strcmp(ext, ".pdf") != 0 && strcmp(ext, ".PDF") != 0))
    {
	fprintf(stderr, "Map: %s should end in .pdf or .svg\n", path);
	return 0;
    }

    /* The game's server always runs in the DRIVE folder, where the client
     * starts it, and the cars and houses load their models from objects/
     * there.  Go there too, so the map is the same wherever it is made
     * from.  A relative map file still means where the command was run.
     */
    file = fullPath(path, full, sizeof(full));
    if (chdir(drivedir) != 0) perror(drivedir);

    /* The scenes the files define, south to north, west to east */
    for (scene = scene_head; scene; scene = scene->next) {
	if (!scene->defined) continue;
	cells = grow(cells, &maxCells, numCells + 1, sizeof(Cell));
	cells[numCells].x = scene->xscene;
	cells[numCells].z = scene->zscene;
	cells[numCells].file = baseName(scene->scenefilename);
	numCells++;
    }
    if (!numCells) {
	fprintf(stderr, "Map: no scenes in %s\n", scene_dir);
	return 0;
    }
    qsort(cells, numCells, sizeof(Cell), cellOrder);

    captureOn(disp);
    for (i = 0; i < numCells; i++) {
	scene = ready_scene(cells[i].x, cells[i].z);
	if (scene) drawScene(disp, scene);
    }
    recording = 0;

    finishColors();
    qsort(faces, numFaces, sizeof(Face), faceOrder);

    memset(&pg, 0, sizeof(pg));
    pg.scenes = numCells;
    for (i = 0; i < numCells; i++) {
	for (j = 0; j < i; j++) {
	    if (strcmp(cells[i].file, cells[j].file) == 0) break;
	}
	if (j == i) pg.files++;
    }
    pg.pieces = findPieces();
    placePage(&pg);
    placeLabels(&pg);

    fp = fopen(file, "wb");
    if (!fp) {
	perror(path);
	return 0;
    }
    ok = svg ? writeSvg(&pg, fp, &raw) : writePdf(&pg, fp, &raw);
    size = ftell(fp);
    if (fclose(fp) != 0) ok = 0;
    if (!ok) {
	fprintf(stderr, "Map: could not write %s\n", path);
	return 0;
    }
    printf("Map: %s, %d scenes, %d polygons and lines, %.1f by %.1f in, "
	"%.1f MB", path, numCells, numFaces, pg.width / 72.0,
	pg.height / 72.0, size / 1e6);
    if (!svg) printf(" (%.1f MB before compression)", raw / 1e6);
    printf("\n");
    return 1;
}
