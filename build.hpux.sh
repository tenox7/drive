#!/bin/sh
# Build DRIVE for HP-UX 11i on PA-RISC, drawing with HP's own OpenGL.
#
#   ./build.hpux.sh          build what changed
#   ./build.hpux.sh clean    build everything again
#
# Run it on the HP.  Needs gcc (4.6.1 for hppa64 is known to work: the one
# on the PATH, else /usr/local/pa20_64/bin/gcc, else set CC) and HP's
# OpenGL in /opt/graphics/OpenGL.  Only a 64-bit gcc has been tried; with
# a 32-bit one the script links the 32-bit X and OpenGL libraries.
#
# HP's OpenGL is 1.1, with no shaders, so HoverWare is built with
# -DHWGL_FIXED_FUNCTION: the GL does the lighting, fog and transforms.
#
# Plain sh and no make: HP's make reads none of the other makefiles.
# Objects go to build/hpux/obj rather than next to the sources, so a tree
# shared with a Mac or a Linux box over NFS keeps their objects.  The
# game ends up in build/hpux/drive, laid out like the Linux tarball, and
# packed as build/DRIVE-hpux-hppa64.tar.gz.

cd "`dirname "$0"`"
ROOT=`pwd`
OUT=$ROOT/build/hpux
OBJ=$OUT/obj
PKG=$OUT/drive
TGZ=$ROOT/build/DRIVE-hpux-hppa64.tar.gz

if [ -z "$CC" ]; then
    CC=gcc
    command -v gcc >/dev/null 2>&1 || CC=/usr/local/pa20_64/bin/gcc
fi
OPT=${OPT:--O2}
# HP's own ar, which HP's ld reads, rather than the GNU one that comes
# with gcc (and that fails on an NFS mount that squashes root)
AR=${AR:-/usr/ccs/bin/ar}
GLDIR=${GLDIR:-/opt/graphics/OpenGL}

die() { echo "build.hpux.sh: $*" >&2; exit 1; }

[ "`uname`" = "HP-UX" ] || die "run this on HP-UX"
[ -f $GLDIR/include/GL/gl.h ] || die "no OpenGL headers in $GLDIR/include"

case "`$CC -dumpmachine 2>/dev/null`" in
hppa64*) GLLIB=$GLDIR/lib/pa20_64; XLIB=/usr/lib/pa20_64 ;;
hppa*)   GLLIB=$GLDIR/lib;         XLIB=/usr/lib/X11R6 ;;
*)       die "$CC is not a gcc for PA-RISC (try PATH=/usr/local/pa20_64/bin:\$PATH)" ;;
esac

if [ "$1" = "clean" ]; then
    rm -rf $OBJ $PKG $TGZ
fi

# The K&R-era sources, as in build.linux.sh.  HPOGL_SUPPRESS_FAST_API
# keeps out GL/glHpInt.h, HP's fast-call API, as other gcc builds do.
LEGACY="-fcommon -std=gnu89 -Wno-implicit-int -Wno-implicit-function-declaration \
 -Wno-return-type -Wno-int-conversion -Wno-incompatible-pointer-types"
BASE="$OPT $LEGACY -D_HPUX_SOURCE"

JPEGF="$BASE -I$OBJ/jpeg"
PNGF="$BASE"
HWF="$BASE -DUSE_X11 -DHWGL_FIXED_FUNCTION -DHPOGL_SUPPRESS_FAST_API \
 -I$ROOT/HW/Inc -I$OBJ/jpeg -DJPEGLIB -I$ROOT/LIBPNG -I$GLDIR/include"
# DRIVE says "not the X11/Motif build" as GLFW and MAC, as on Linux.
D=$ROOT/DRIVE
DRIVEF="$BASE -DGLFW -DMAC -I$D/server/objects -I$D/libnum -I$D/libphysics \
 -I$D/include -I$ROOT/HW/Inc -I$D/libprims"

# compile DIR FLAGS FILE...: compile DIR/FILE.c into $OBJ/DIR, if it is
# newer than its object.  Headers are not tracked: build clean after
# changing one.
compile() {
    dir=$1; flags=$2; shift 2
    mkdir -p $OBJ/$dir
    for f in "$@"; do
        case $dir in
        jpeg) src=$OBJ/jpeg/$f.c ;;     # the copy, see below
        *)    src=$ROOT/$dir/$f.c ;;
        esac
        o=$OBJ/$dir/$f.o
        if [ -f $o ] && [ -z "`find $src -newer $o`" ]; then
            continue
        fi
        echo "  CC $dir/$f.c"
        $CC $flags -c $src -o $o || exit 1
    done
}

# archive LIB DIR FILE...: put those objects into $OBJ/LIB
archive() {
    lib=$OBJ/$1; dir=$2; shift 2
    objs=
    for f in "$@"; do objs="$objs $OBJ/$dir/$f.o"; done
    rm -f $lib
    $AR rc $lib $objs || exit 1
}

echo "==> libjpeg"
# Copied, with a jconfig.h of our own: "jconfig.h" is looked up next to
# jpeglib.h first, and the tree may hold one configure made elsewhere.
mkdir -p $OBJ/jpeg
for f in $ROOT/JPEG/j*.c $ROOT/JPEG/*.h; do
    b=`basename $f`
    [ $b = jconfig.h ] && continue
    if [ ! -f $OBJ/jpeg/$b ] || [ -n "`find $f -newer $OBJ/jpeg/$b`" ]; then
        cp $f $OBJ/jpeg/$b
    fi
done
[ -f $OBJ/jpeg/jconfig.h ] || cat > $OBJ/jpeg/jconfig.h <<'EOF'
/* jconfig.h for HP-UX and gcc, by build.hpux.sh */
#define HAVE_PROTOTYPES
#define HAVE_UNSIGNED_CHAR
#define HAVE_UNSIGNED_SHORT
#define HAVE_STDDEF_H
#define HAVE_STDLIB_H
#ifdef JPEG_INTERNALS
#define INLINE __inline__
#endif
EOF
JPEG="jcapimin jcapistd jctrans jcparam jdatadst jcinit jcmaster jcmarker
 jcmainct jcprepct jccoefct jccolor jcsample jchuff jcphuff jcdctmgr jfdctfst
 jfdctflt jfdctint jdapimin jdapistd jdtrans jdatasrc jdmaster jdinput
 jdmarker jdhuff jdphuff jdmainct jdcoefct jdpostct jddctmgr jidctfst
 jidctflt jidctint jidctred jdsample jdcolor jquant1 jquant2 jdmerge jcomapi
 jutils jerror jmemmgr jmemnobs"
compile jpeg "$JPEGF" $JPEG
archive libjpeg.a jpeg $JPEG

echo "==> libpng helpers"
compile LIBPNG "$PNGF" readpng writepng

echo "==> HoverWare"
HWCOMMON="hwDisplay hwFileIO hwHash hwSelect hwShapes hwStrings hwUtils
 polytext fontdata ppm spline texfont hwParse hwWrite"
HWOBJECTS="hwBox hwCamera hwCone hwData hwDisc hwEnviron hwFile hwGroup
 hwImage hwLight hwMesh hwOrient hwPolygon hwPolyline hwPolymarker hwStrip
 hwQuads hwRing hwSphere hwSpinner hwSurface hwSurfRev hwSweep hwText
 hwText2D hwTexture hwTimer hwTorus hwTriangles"
HWGUI="hwButton hwFont hwGauge hwGuiUtil hwJoystick hwLabel hwLayout
 hwRowCol hwToggle"
HWGL="gl_graph gl_visual gl_camera gl_list gl_state x11_visual
 glues_mipmap glues_project"
compile HW/Common "$HWF" $HWCOMMON
compile HW/Objects "$HWF" $HWOBJECTS
compile HW/GUI "$HWF" $HWGUI
compile HW/Null "$HWF" null
compile HW/GLES "$HWF" $HWGL
HWNULL=
for f in $HWCOMMON; do HWNULL="$HWNULL $OBJ/HW/Common/$f.o"; done
for f in $HWOBJECTS; do HWNULL="$HWNULL $OBJ/HW/Objects/$f.o"; done
for f in $HWGUI; do HWNULL="$HWNULL $OBJ/HW/GUI/$f.o"; done
HWNULL="$HWNULL $OBJ/HW/Null/null.o $OBJ/LIBPNG/readpng.o $OBJ/LIBPNG/writepng.o"
HWGLO=
for f in $HWGL; do HWGLO="$HWGLO $OBJ/HW/GLES/$f.o"; done
rm -f $OBJ/libhwnull.a $OBJ/libhwgl.a
$AR rc $OBJ/libhwnull.a $HWNULL || exit 1
$AR rc $OBJ/libhwgl.a $HWNULL $HWGLO || exit 1

echo "==> DRIVE"
LIBNUM="curvefit dmatrix gaussj imatrix integrate ivector ludcmp matrix
 nrerror ode quaternion root"
LIBPHYSICS="collision pobj_state pobject pobjst_sim"
LIBPRIMS="circle extrusion mesh2strip mesh_cone mesh_surfrev spl_cone
 spl_extr spl_sphere spl_surfrev stacknots stackvf trim_pln utils whatstring"
PHYSICS="ballistic car common gears intersect plane simple ufop xfighterp"
OBJECTS="FokD7 T34 banks barn bridge bump checkpt conifer countach curve
 curvegdrail curvewall deciduous fence flames flat graftal ground guardrail
 hill hillroad hillxroad house lamp land_mine ltube mailbox mcycle minivan
 mound obj_list obj_utils oval parkinglot pillar police polyline pond
 railroad ramp road rocket_car rubble sedan shell sign silo skyscraper
 sphere spiral splroad stoplight teleline twistramp ufo wall wormhole
 xfighter"
SERVER="connection mapexport parse_config parse_scene random_scene
 read_scene scene server_interface spline surface_chars textgad town"
SHARED="dirent_win dlist fastmalloc filenames ipc message nquery random
 scanargs utils version"
CLIENT="camera hwdash hwmap clook daylight disp_ctrl drive_msg drive_sb
 explosion frame headlight joystick parse_rcfile sound stars"
compile DRIVE/libnum "$DRIVEF" $LIBNUM
compile DRIVE/libphysics "$DRIVEF" $LIBPHYSICS
compile DRIVE/libprims "$DRIVEF" $LIBPRIMS
compile DRIVE/server/drive_physics "$DRIVEF" $PHYSICS
compile DRIVE/server/objects "$DRIVEF" $OBJECTS
compile DRIVE/server "$DRIVEF" $SERVER drive_server
compile DRIVE/shared "$DRIVEF" $SHARED
compile DRIVE/client "$DRIVEF" $CLIENT drive
archive libnum.a DRIVE/libnum $LIBNUM
archive libphysics.a DRIVE/libphysics $LIBPHYSICS
archive libprims.a DRIVE/libprims $LIBPRIMS
archive drive_physics.a DRIVE/server/drive_physics $PHYSICS
archive objects.a DRIVE/server/objects $OBJECTS
archive server.a DRIVE/server $SERVER
archive shared.a DRIVE/shared $SHARED
archive client.a DRIVE/client $CLIENT

# HP's ld reads each archive once, in order: name the group twice for
# the calls that go back and forth between them.
cd $OBJ
SRVLIBS="server.a libnum.a libphysics.a libprims.a drive_physics.a
 objects.a shared.a libhwnull.a libjpeg.a"
CLILIBS="client.a shared.a libhwgl.a libjpeg.a"

echo "  LD drive_server"
$CC -o drive_server DRIVE/server/drive_server.o $SRVLIBS $SRVLIBS \
    -lcurses -lpthread -lm || exit 1

echo "  LD drive"
$CC -o drive DRIVE/client/drive.o $CLILIBS $CLILIBS \
    -L$GLLIB -L$XLIB -lGL -lXext -lX11 -lpthread -lm || exit 1

echo "==> $PKG"
rm -rf $PKG
mkdir -p $PKG/DRIVE
cp $ROOT/run.sh $ROOT/justdrive.sh $PKG/
cp $OBJ/drive $OBJ/drive_server $PKG/DRIVE/
cd $ROOT/DRIVE
cp drive_help drive_blocks sound.cnf $PKG/DRIVE/
# HP's tar warns about each file whose owner it can not name, which is
# every file on an NFS mount that maps root to another uid.
quiet() { grep -v "couldn't get uname" >&2; }
(tar cf - pixmaps scenes constructs objects textures 2>&1 >&3 | quiet) 3>&1 |
    (cd $PKG/DRIVE; tar xf -)
cd $OUT
(tar cf - drive 2>&1 >&3 | quiet) 3>&1 | gzip -9 > $TGZ || exit 1

echo
echo "Built $PKG and $TGZ"
echo "Run $PKG/justdrive.sh, or $PKG/run.sh for the server console."
