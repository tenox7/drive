#!/bin/sh
# Straight into free driving: unlimited practice, car already spawned.
# The server runs hidden inside the game, so there is only the one window.
#   ./justdrive.sh              Sports Car
#   ./justdrive.sh "Police Car" any name from the vehicle list
#
# Vehicles: Sports Car, Rocket Car, Sedan, Minivan, Police Car, Motorcycle,
#           Tank, UFO, X Fighter
set -e

VEHICLE=${1:-Sports Car}

cd "$(dirname "$0")/DRIVE"

case "$(uname)" in
Darwin)       BUILD=../build.macos.sh ;;
MINGW*|MSYS*) BUILD=../build.windows.sh; EXE=.exe ;;
HP-UX)        BUILD=../build.hpux.sh
    # That builds out of the tree, into build/hpux/drive: run that copy.
    if [ -x $BUILD ]; then
        [ -x ../build/hpux/drive/DRIVE/drive ] || $BUILD
        cd ../build/hpux/drive/DRIVE
    fi ;;
*)            BUILD=../build.linux.sh ;;
esac

if [ ! -x ./drive$EXE ] || [ ! -x ./drive_server$EXE ]; then
    [ -x "$BUILD" ] || { echo "Not built, and no $BUILD to build it with."; exit 1; }
    $BUILD
fi

echo "Practice mode, no time limit.  Driving a $VEHICLE."
echo "Mouse inside the window: up = throttle, down = brake.  'r' respawns."
# Exported first: HP-UX's sh does not pass "VAR=x exec cmd" on to cmd.
DRIVE_LOCAL_SERVER=1 DRIVE_PRACTICE_MODE=1 DRIVE_AUTOSTART_MODE=1
DRIVE_VEHICLE=$VEHICLE
export DRIVE_LOCAL_SERVER DRIVE_PRACTICE_MODE DRIVE_AUTOSTART_MODE DRIVE_VEHICLE
exec ./drive$EXE localhost
