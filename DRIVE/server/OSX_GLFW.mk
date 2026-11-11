OBJS=connection.o \
	mapexport.o \
	parse_config.o \
	parse_scene.o \
	random_scene.o \
	read_scene.o \
	scene.o \
	server_interface.o \
	spline.o \
	surface_chars.o \
        textgad.o \
	town.o
OBJ1=$(OBJS) drive_server.o

LIBS=../server.a

#OPTG=-O2
OPTG=-g
LEGACY=-fcommon -std=gnu89 -Wno-implicit-int -Wno-implicit-function-declaration -Wno-return-type -Wno-int-conversion -Wno-incompatible-pointer-types -Wno-deprecated-non-prototype -Wno-deprecated-declarations
CC=clang
CFLAGS=$(OPTG) -DGLFW -DMAC -I../libnum -I../libphysics -I../include -I../../HW/Inc -I../libprims $(LEGACY) -MMD -MP

all:	$(LIBS)

clean:
	rm -f *.o *.d $(LIBS)

../server.a:     $(OBJ1)
	rm -f $@
	ar rv $@ $(OBJS)

# Rebuild objects when a header they include changes: -MMD in CFLAGS
# writes these .d files, and -MP lets a header be deleted.
-include $(wildcard *.d)
