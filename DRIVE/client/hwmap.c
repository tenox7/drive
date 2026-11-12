/*
 * hwmap.c - Live map for the GLFW build.
 *
 * A square in the top right corner of the 3D view shows the world from
 * straight above, centred on the car.  It is the real scene geometry,
 * drawn a second time through a camera that looks down: the static
 * segment of every scene the server has sent, plus this frame's moving
 * objects, but not the grass, which leaves the map plain there.  The map
 * tells the server how far it reaches (CLI_MAP_RANGE), and the server
 * sends the scenes out there too (SRV_MAP_SCENE), beyond the few near
 * enough for the 3D view.  A frame, an arrow for the car, dots for the
 * other cars, a north mark and a scale bar go on top as GUI overlay.
 *
 *	m	map on / off
 *	] [	zoom in / out
 *	n	north-up / heading-up
 */

#include "object.h"		/* Brings hw.h, which has no include guard */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

#include "global.h"
#include "message.h"
#include "newMessage.h"
#include "sockets.h"
#include "gauge.h"
#include "drive.h"
#include "daylight.h"
#include "TexFont.h"

extern hwDisplay disp;
extern void draw_hw_seg(float xform[4][4], int seg);	/* frame.c */

/* How many feet the map is across, at each zoom level. */
static float mapWidth[] = { 250, 500, 1000, 2000, 4000, 8000, 16000 };
#define NUM_ZOOMS	((int)(sizeof(mapWidth) / sizeof(mapWidth[0])))

static int mapOn = 1;
static int mapZoom = 3;			/* 2000 ft: one scene across */
static int mapHeadingUp = 0;		/* 0: north (+Z) is up */

/* A narrow field of view from high up is close to a flat plan view. */
#define MAP_FOV		10.0		/* degrees */
#define MAP_BELOW	3000.0		/* feet of world drawn below the car */
#define MAP_FRACTION	0.33		/* of the 3D view's shorter side */
#define MAP_MIN_SIDE	96		/* pixels; any smaller and no map */

#define FRAME_COLOR	0xFFB8C4CE
#define ARROW_COLOR	0xFFFFD060
#define OUTLINE_COLOR	0xFF101418
#define LABEL_COLOR	0xFFFFFFFF
#define PANEL_COLOR	0xB0101418	/* drawn blended */

#define ROUND(v)	((int)floor((v) + 0.5))

/* The ground, and where no scene has been sent yet: an off-white, like
 * the paper of a map, so that roads, lawns and buildings stand out.  A
 * scene that comes in late then adds only what stands on the ground.
 */
static float mapPaper[3] = { 0.93, 0.92, 0.89 };

/****************************************************************************
 * Scenes.  The client keeps every segment the server sends, so the map can
 * still show scenes the server stopped sending once the car drove away.
 * One static segment per 2000 ft scene square.  A server with the map
 * says which square each one is, with SRV_MAP_SCENE; with an older one
 * that is never known, and every scene is drawn.
 */
typedef struct {
    int segment;
    int hasCell;			/* Has the server said where it is? */
    int cellX, cellZ;
} MapScene;

static MapScene *scenes;
static int numScenes, maxScenes;

/* The scene drawn with segment, added if it is new.  NULL if out of
 * memory.
 */
static MapScene *keepScene(int segment)
{
    int i;

    for (i = 0; i < numScenes; i++) {
	if (scenes[i].segment == segment) return &scenes[i];
    }

    if (numScenes == maxScenes) {
	int newMax = maxScenes ? maxScenes * 2 : 64;
	MapScene *more = realloc(scenes, newMax * sizeof(MapScene));

	if (!more) return NULL;
	scenes = more;
	maxScenes = newMax;
    }
    scenes[numScenes].segment = segment;
    scenes[numScenes].hasCell = 0;
    scenes[numScenes].cellX = scenes[numScenes].cellZ = 0;
    return &scenes[numScenes++];
}

/* What frame_update() and frame_static_seg() last set; the objects that
 * follow are drawn with it.
 */
static float curColor[3];
static unsigned int curInvis;

/* Called from frame_static_seg() for each scene it draws. */
void mapFrameScene(int segment)
{
    /* The objects after a static segment get the invisibility it set */
    curInvis = cstate.global_nameset_bits;
    (void)keepScene(segment);
}

/* Called for SRV_MAP_SCENE: segment is the scene in square x, z.  The 3D
 * view may have drawn it already, or it may be too far away for that.
 */
void mapServerScene(int segment, int x, int z)
{
    MapScene *s = keepScene(segment);
    int i;

    if (!s) return;
    s->hasCell = 1;
    s->cellX = x;
    s->cellZ = z;

    /* A scene the server read again is a new segment in the same square:
     * forget the old one.
     */
    for (i = 0; i < numScenes; ) {
	if (scenes[i].segment != segment && scenes[i].hasCell
		&& scenes[i].cellX == x && scenes[i].cellZ == z) {
	    scenes[i] = scenes[--numScenes];
	}
	else i++;
    }
}

/****************************************************************************
 * This frame's moving objects, as frame_matrix() drew them.
 */
typedef struct {
    float xform[4][4];
    float color[3];
    unsigned int invis;
    int segment, connection;
} MapObject;

static MapObject *objects;
static int numObjects, maxObjects;

/* Called from frame_update() with what it set for the next object. */
void mapSetUpdate(float color[3], unsigned int invis)
{
    curColor[0] = color[0];
    curColor[1] = color[1];
    curColor[2] = color[2];
    curInvis = invis;
}

/* Called from frame_matrix() for every moving object, our own car too. */
void mapAddObject(float xform[4][4], int segment, int connection)
{
    MapObject *o;

    if (numObjects == maxObjects) {
	int newMax = maxObjects ? maxObjects * 2 : 64;
	MapObject *more = realloc(objects, newMax * sizeof(MapObject));

	if (!more) return;
	objects = more;
	maxObjects = newMax;
    }

    o = &objects[numObjects++];
    memcpy(o->xform, xform, sizeof(o->xform));
    memcpy(o->color, curColor, sizeof(o->color));
    o->invis = curInvis;
    o->segment = segment;
    o->connection = connection;
}

/* Called from frame_end() once the frame is on screen. */
void mapEndFrame(void)
{
    numObjects = 0;
}

/****************************************************************************
 * Keys
 */
void mapToggle(void)
{
    mapOn = !mapOn;
}

/* The zoom keys and "n" also bring a hidden map back, so they always do
 * something you can see.
 */
void mapZoomIn(void)
{
    if (mapOn && mapZoom > 0) mapZoom--;
    mapOn = 1;
}

void mapZoomOut(void)
{
    if (mapOn && mapZoom < NUM_ZOOMS - 1) mapZoom++;
    mapOn = 1;
}

void mapToggleHeadingUp(void)
{
    if (mapOn) mapHeadingUp = !mapHeadingUp;
    mapOn = 1;
}

/****************************************************************************
 * Layout.  Everything in window pixels from the top left, like the rest
 * of the GUI overlay.
 */
static int mapX, mapY, mapSide;		/* The map's square */
static int winHeight;
static float mapScale = 1.0;		/* The dash's: about 2 on Retina */
static int mapDrawn;			/* Did mapDraw3D() draw this frame? */

/* Right and up on the map, as world X,Z directions, and the car's heading */
static float rightX = 1.0, rightZ = 0.0, upX = 0.0, upZ = 1.0;
static float headX = 0.0, headZ = 1.0;

static int placeMap(void)
{
    int viewW, viewH, side, margin;

    dashViewArea(&viewW, &viewH, &winHeight, &mapScale);

    side = (int)((viewW < viewH ? viewW : viewH) * MAP_FRACTION);
    if (side < MAP_MIN_SIDE) return 0;

    margin = ROUND(10.0 * mapScale);
    mapSide = side;
    mapX = viewW - side - margin;
    mapY = margin;
    return 1;
}

static void mapAxes(void)
{
    /* The car's own +Z is its forward direction */
    float hx = radar.xform[2][0], hz = radar.xform[2][2];
    float len = sqrt(hx*hx + hz*hz);

    /* Pointing straight up or down there is no heading; keep the last */
    if (len > 0.001) {
	headX = hx / len;
	headZ = hz / len;
    }

    if (mapHeadingUp) {
	upX = headX;
	upZ = headZ;
	rightX = headZ;
	rightZ = -headX;
    }
    else {
	upX = 0.0;
	upZ = 1.0;
	rightX = 1.0;
	rightZ = 0.0;
    }
}

/*
 * Tell the server how far around the car the map shows, so it also sends
 * the scenes out there, not just the ones near enough to see in 3D.  It
 * makes them up if nobody has been there yet.  A server from before the
 * map ignores this, and the map shows only what the 3D view was sent.
 */
static void sendRange(float range)
{
    static float sent = 0.0;		/* What a new connection starts with */
    struct CliMapRange msg;

    if (range == sent || !server_socket) return;
    sent = range;

    msg.MsgType = CLI_MAP_RANGE;
    msg.MsgLength = CLI_MAP_RANGE_SIZE;
    msg.range = range;
    if (PutMsg((struct IPCMsg *)&msg, server_socket->socketnum))
	FlushMsg(server_socket->socketnum);
}

/****************************************************************************
 * What the map leaves out.  The grass: the ground, hills and mounds are
 * meshes with a random color at each corner, which from up here is only
 * speckle that hides the roads, so the map's paper shows there instead.
 * And zoomed out, most objects (trees, signs, posts) are smaller than a
 * pixel, and drawing thousands of them only slows the game down, so the
 * map leaves out whatever is smaller than that.
 */
#define HUGE_SIZE	1e30f		/* Size not known: always draw */
#define GRASS		-1.0f		/* Never drawn */

/* Each object segment's longest side, in its own units, or GRASS, by
 * segment number; 0 until worked out.
 */
static float *segSize;
static int segSizeLen;

/* A mesh with a color at each corner: the ground, a hill or a mound. */
static int isGrass(hwObject o)
{
    void *v;

    return (o->parent == hwMesh)
	&& (o->inquire(o, hwStrHasRGB, &v) == HW_TYPE_1B)
	&& *(hwInt32 *)v;
}

static float objectSize(int segment)
{
    struct HwObjCache *c;
    float size = 0.0;
    int i, k;

    if (segment < 0) return HUGE_SIZE;
    if (segment >= segSizeLen) {
	int newLen = segment * 2 + 256;
	float *more = realloc(segSize, newLen * sizeof(float));

	if (!more) return HUGE_SIZE;
	memset(more + segSizeLen, 0, (newLen - segSizeLen) * sizeof(float));
	segSize = more;
	segSizeLen = newLen;
    }
    if (segSize[segment] != 0.0) return segSize[segment];

    c = findHwSegment(segment);
    if (!c) return HUGE_SIZE;		/* Not here yet; try again later */

    if (c->segList || !c->objList) size = HUGE_SIZE;	/* Another list */
    for (i = 0; i < c->objListSize && size < HUGE_SIZE; i++) {
	hwObject o = c->objList[i];
	void *v;
	float *b;

	if (!o) continue;
	if (isGrass(o)) {
	    size = GRASS;
	    break;
	}
	if (o->inquire(o, hwStrBounds, &v) != HW_MAKE_TYPE(HW_TYPE_FLOAT, 6)) {
	    size = HUGE_SIZE;
	    break;
	}
	b = v;
	for (k = 0; k < 3; k++) {
	    if (b[k+3] < b[k]) size = HUGE_SIZE;	/* Empty, or not known */
	    else if (b[k+3] - b[k] > size) size = b[k+3] - b[k];
	}
    }

    /* Nothing in it at all draws nothing, so is as good as tiny */
    segSize[segment] = (size > 0.0 || size == GRASS) ? size : 1e-6f;
    return segSize[segment];
}

/* The square of how much a matrix scales things up, at most. */
static float matScale2(float m[4][4])
{
    float s, most = 0.0;
    int i;

    for (i = 0; i < 3; i++) {
	s = m[i][0]*m[i][0] + m[i][1]*m[i][1] + m[i][2]*m[i][2];
	if (s > most) most = s;
    }
    return most;
}

/* A scene's static segment, leaving out the grass and objects smaller
 * than minSize.
 */
static void drawScene(int segment, float minSize)
{
    struct HwObjCache *c = findHwSegment(segment);
    int i;

    if (!c) return;
    if (!c->segList) {
	draw_hw_seg(NULL, segment);
	return;
    }
    for (i = 0; i < c->objListSize; i++) {
	float size = objectSize(c->segList[i]);

	if (size == GRASS) continue;
	if ((size < HUGE_SIZE)
		&& (size*size * matScale2(c->matList[i]) < minSize*minSize))
	    continue;
	draw_hw_seg(c->matList[i], c->segList[i]);
    }
}

/****************************************************************************
 * The world from above.  Called from client_update() after the 3D view is
 * drawn and before the GUI overlay is queued.
 */
void mapDraw3D(void)
{
    static hwCamStruct cam;		/* Zero: no skew, jitter or mirror */
    static hwSurfaceType surf;
    float width, height, reach, x0, z0, dx, dz;
    int i, glY;

    mapDrawn = 0;
    if (!mapOn || !disp || !placeMap()) {
	sendRange(0.0);
	return;
    }
    mapAxes();

    /* Out to the map's corners, the furthest it reaches from the car */
    sendRange(mapWidth[mapZoom] * 0.7072);

    /* GL counts the viewport from the bottom of the window */
    glY = winHeight - mapY - mapSide;

    /* Clear just the map's square, and start a second view in it.  The
     * camera can only be set once per update, so this resets it.
     */
    disp->viewport(disp, mapX, glY, mapSide, mapSide);
    disp->scissor(disp, mapX, glY, mapSide, mapSide);
    disp->backgroundColor(disp, mapPaper);
    disp->update(disp, HW_UPDATE_CLEAR | HW_UPDATE_MATRIX);
    restore_background_color();

    /* Straight down from high above the car */
    width = mapWidth[mapZoom];
    height = (width * 0.5) / tan(MAP_FOV * 0.5 * M_PI / 180.0);

    cam.perspective = 1;
    cam.pos[0] = radar.xpos;
    cam.pos[1] = radar.ypos + height;
    cam.pos[2] = radar.zpos;
    cam.dir[0] = 0.0;
    cam.dir[1] = -1.0;
    cam.dir[2] = 0.0;
    cam.up[0] = upX;
    cam.up[1] = 0.0;
    cam.up[2] = upZ;
    cam.field = MAP_FOV;
    cam.aspect = 1.0;
    cam.planes[0] = height * 0.5;
    cam.planes[1] = height + (radar.ypos > 0.0 ? radar.ypos : 0.0) + MAP_BELOW;
    disp->setCamera(disp, &cam);

    /* No haze from up here, and daylight even at night */
    disp->doFog(disp, HW_FALSE, mapPaper);
    daylight_map_light();

    /* Scenes near enough to show.  The map turns, so allow for its
     * corners, and for objects that stick out of their square.
     */
    reach = width * 0.7072 + 200.0;
    for (i = 0; i < numScenes; i++) {
	MapScene *s = &scenes[i];

	if (s->hasCell) {
	    x0 = s->cellX * SCENE_SIZE - SCENE_SIZE * 0.5;
	    z0 = s->cellZ * SCENE_SIZE - SCENE_SIZE * 0.5;
	    dx = (radar.xpos < x0) ? x0 - radar.xpos
	       : (radar.xpos > x0 + SCENE_SIZE) ? radar.xpos - x0 - SCENE_SIZE
	       : 0.0;
	    dz = (radar.zpos < z0) ? z0 - radar.zpos
	       : (radar.zpos > z0 + SCENE_SIZE) ? radar.zpos - z0 - SCENE_SIZE
	       : 0.0;
	    if (dx*dx + dz*dz > reach*reach) continue;
	}
	disp->setInvisibility(disp, ALL_INVISIBILITY_BITS,
	    cstate.global_nameset_bits);
	drawScene(s->segment, width / mapSide);	/* A pixel, in feet */
    }

    /* Moving objects, but not our own car: the arrow shows that */
    for (i = 0; i < numObjects; i++) {
	MapObject *o = &objects[i];

	if (o->connection == connection_id) continue;
	surf.color[0] = o->color[0];
	surf.color[1] = o->color[1];
	surf.color[2] = o->color[2];
	disp->surfAttrs(disp, &surf);
	disp->setInvisibility(disp, ALL_INVISIBILITY_BITS, o->invis);
	draw_hw_seg(o->xform, o->segment);
    }

    disp->scissor(disp, 0, 0, 0, 0);
    dashEndOverlay();
    mapDrawn = 1;
}

/****************************************************************************
 * GUI overlay, queued from drawDashboard().
 */
static int mapFont(void)
{
    float size = 12.0 * mapScale;

    return (size < 15.0) ? 12 : (size < 21.0) ? 18 : 24;
}

static void box(hwInt32 flags, int color, int x, int y, int w, int h)
{
    disp->guiRectangle(disp, flags, color, x, y, w, h, 0);
}

/* World X,Z to map pixels.  Returns 0 if it falls outside the map. */
static int toMap(float wx, float wz, int *x, int *y)
{
    float k = mapSide / mapWidth[mapZoom];
    float dx = wx - radar.xpos, dz = wz - radar.zpos;

    *x = mapX + mapSide/2 + ROUND((dx * rightX + dz * rightZ) * k);
    *y = mapY + mapSide/2 - ROUND((dx * upX + dz * upZ) * k);
    return (*x >= mapX) && (*x < mapX + mapSide)
	&& (*y >= mapY) && (*y < mapY + mapSide);
}

static void disc(int color, int cx, int cy, float r)
{
    hwInt32 pts[2*12];
    int i;

    for (i = 0; i < 12; i++) {
	float a = i * (2.0 * M_PI / 12.0);

	pts[2*i]   = cx + ROUND(r * cos(a));
	pts[2*i+1] = cy + ROUND(r * sin(a));
    }
    disp->guiPolygon(disp, 0, color, 12, pts);
}

static int packColor(float rgb[3])
{
    int r = ROUND(rgb[0] * 255.0), g = ROUND(rgb[1] * 255.0),
	b = ROUND(rgb[2] * 255.0);

    if (r < 0) r = 0;
    if (r > 255) r = 255;
    if (g < 0) g = 0;
    if (g > 255) g = 255;
    if (b < 0) b = 0;
    if (b > 255) b = 255;
    return (int)(0xFF000000u | (r << 16) | (g << 8) | b);
}

/* A dart at the map's centre, pointing where the car points. */
static void drawArrow(void)
{
    /* Across, along: tip, right wing, notch, left wing */
    static const float shape[4][2] = {
	{ 0.0, 1.0 }, { 0.65, -0.8 }, { 0.0, -0.35 }, { -0.65, -0.8 }
    };
    float r = 9.0 * mapScale, fx, fy, rx, ry;
    int cx = mapX + mapSide/2, cy = mapY + mapSide/2;
    hwInt32 pts[2*5];
    int i;

    /* Forward and right on screen, where y grows downwards */
    fx = headX * rightX + headZ * rightZ;
    fy = -(headX * upX + headZ * upZ);
    rx = -fy;
    ry = fx;

    for (i = 0; i < 4; i++) {
	pts[2*i]   = cx + ROUND((shape[i][1] * fx + shape[i][0] * rx) * r);
	pts[2*i+1] = cy + ROUND((shape[i][1] * fy + shape[i][0] * ry) * r);
    }
    pts[8] = pts[0];
    pts[9] = pts[1];

    disp->guiPolygon(disp, 0, ARROW_COLOR, 4, pts);
    disp->guiPolyline(disp, HW_GUI_SMOOTH, OUTLINE_COLOR, 5, pts);
}

/* "N" on a dark tile, just inside the edge on the north side. */
static void drawNorth(void)
{
    int size = mapFont();
    TexFont *txf = txfLoadStaticFont(size);
    int w = 0, asc = 0, desc = 0, half, x, y;
    float reach;

    txfGetStringMetrics(txf, (unsigned char *)"N", 1, &w, &asc, &desc);
    half = ((asc > w) ? asc : w) / 2 + ROUND(3.0 * mapScale);
    reach = mapSide * 0.5 - half - ROUND(3.0 * mapScale);

    /* North is world +Z: on screen that is (rightZ, -upZ) */
    x = mapX + mapSide/2 + ROUND(rightZ * reach);
    y = mapY + mapSide/2 - ROUND(upZ * reach);

    box(HW_GUI_BLEND, PANEL_COLOR, x - half, y - half, 2*half, 2*half);
    disp->guiText(disp, txf, LABEL_COLOR,
	HW_TEXT_ALIGN_LEFT, HW_TEXT_ALIGN_BOTTOM, size,
	x - w/2, y + asc/2, (unsigned char *)"N");
}

/* The longest round 1, 2 or 5 times a power of ten that fits in max. */
static float niceLength(float max)
{
    float p = 1.0;

    while (p * 10.0 <= max) p *= 10.0;
    if (p * 5.0 <= max) return p * 5.0;
    if (p * 2.0 <= max) return p * 2.0;
    return p;
}

/* A bar at the bottom left with how many feet it spans. */
static void drawScaleBar(void)
{
    int size = mapFont();
    TexFont *txf = txfLoadStaticFont(size);
    float feet = niceLength(mapWidth[mapZoom] / 3.0);
    int len = ROUND(feet * mapSide / mapWidth[mapZoom]);
    int pad = ROUND(6.0 * mapScale);
    int line = ROUND(2.0 * mapScale);
    int tick = ROUND(5.0 * mapScale);
    int w = 0, asc = 0, desc = 0, x0, y0, wide;
    char label[32];

    sprintf(label, "%d ft", (int)feet);
    txfGetStringMetrics(txf, (unsigned char *)label, strlen(label),
	&w, &asc, &desc);
    wide = (w > len) ? w : len;

    /* Bar along the bottom, label above it */
    x0 = mapX + 2*pad;
    y0 = mapY + mapSide - 2*pad;

    box(HW_GUI_BLEND, PANEL_COLOR, x0 - pad, y0 - tick - asc - 2*pad,
	wide + 2*pad, tick + asc + 3*pad);
    box(0, LABEL_COLOR, x0, y0 - line, len, line);
    box(0, LABEL_COLOR, x0, y0 - tick, line, tick);
    box(0, LABEL_COLOR, x0 + len - line, y0 - tick, line, tick);
    disp->guiText(disp, txf, LABEL_COLOR,
	HW_TEXT_ALIGN_LEFT, HW_TEXT_ALIGN_BOTTOM, size,
	x0, y0 - tick - pad, (unsigned char *)label);
}

void mapDrawOverlay(void)
{
    int border, i, x, y;

    if (!mapOn || !mapDrawn) return;

    /* Frame, just outside the picture */
    border = ROUND(2.0 * mapScale);
    if (border < 1) border = 1;
    box(0, FRAME_COLOR, mapX - border, mapY - border,
	mapSide + 2*border, border);
    box(0, FRAME_COLOR, mapX - border, mapY + mapSide,
	mapSide + 2*border, border);
    box(0, FRAME_COLOR, mapX - border, mapY, border, mapSide);
    box(0, FRAME_COLOR, mapX + mapSide, mapY, border, mapSide);

    /* Other cars, as dots in their own colours */
    for (i = 0; i < numObjects; i++) {
	MapObject *o = &objects[i];

	if (o->connection == 0 || o->connection == connection_id) continue;
	if (!toMap(o->xform[3][0], o->xform[3][2], &x, &y)) continue;
	disc(OUTLINE_COLOR, x, y, 5.0 * mapScale);
	disc(packColor(o->color), x, y, 3.5 * mapScale);
    }

    drawScaleBar();
    drawNorth();
    drawArrow();
}
