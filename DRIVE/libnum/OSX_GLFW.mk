OBJS=curvefit.o \
	dmatrix.o \
	gaussj.o \
	imatrix.o \
	integrate.o \
	ivector.o \
	ludcmp.o \
	matrix.o \
	nrerror.o \
	ode.o \
	quaternion.o \
	root.o

#OPTG=-O2
OPTG=-g
LEGACY=-fcommon -std=gnu89 -Wno-implicit-int -Wno-implicit-function-declaration -Wno-return-type -Wno-int-conversion -Wno-incompatible-pointer-types -Wno-deprecated-non-prototype -Wno-deprecated-declarations
CC=clang
CFLAGS=$(OPTG) $(LEGACY) -MMD -MP

LIBS=../libnum.a

all:	$(LIBS)

clean:
	rm -f *.o *.d $(LIBS)

../libnum.a:     $(OBJS)
	rm -f $@
	ar rv $@ $(OBJS)

# Rebuild objects when a header they include changes: -MMD in CFLAGS
# writes these .d files, and -MP lets a header be deleted.
-include $(wildcard *.d)
