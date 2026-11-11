OBJS=ballistic.o \
	car.o \
	common.o \
	gears.o \
	intersect.o \
	plane.o \
	simple.o \
	ufop.o \
	xfighterp.o

LIBS=../../drive_physics.a

#OPTG=-O2
OPTG=-g
LEGACY=-fcommon -std=gnu89 -Wno-implicit-int -Wno-implicit-function-declaration -Wno-return-type -Wno-int-conversion -Wno-incompatible-pointer-types -Wno-deprecated-non-prototype -Wno-deprecated-declarations
CC=clang
CFLAGS=$(OPTG) -DGLFW -DMAC -I../../libnum -I../../libphysics -I../../include -I../../../HW/Inc -I../objects -I../../libprims $(LEGACY) -MMD -MP

all:	$(LIBS)

clean:
	rm -f *.o *.d $(LIBS)

../../drive_physics.a:     $(OBJS)
	rm -f $@
	ar rv $@ $(OBJS)

# Rebuild objects when a header they include changes: -MMD in CFLAGS
# writes these .d files, and -MP lets a header be deleted.
-include $(wildcard *.d)
