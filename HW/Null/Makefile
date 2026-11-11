OBJ=Objs/
INC=../Inc/

HDRS=$(INC)hw.h $(INC)hw_os.h $(INC)hw_display.h

OBJS=$(OBJ)null.o

OPTG=-O +Olibcalls
CC=c89 -D_HPUX_SOURCE
CFLAGS=$(OPTG) -I$(INC) -MMD -MP

all:	../$(OBJ)Null.o

../$(OBJ)Null.o:	$(OBJS)
	ld -r $(OBJS) -o ../$(OBJ)Null.o

$(OBJ)null.o:	null.c $(HDRS)
	$(CC) $(CFLAGS) null.c -c -o $@

# Rebuild objects when a header they include changes: -MMD in CFLAGS
# writes these .d files, and -MP lets a header be deleted.
-include $(wildcard $(OBJ)*.d)
