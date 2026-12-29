NAME = flip
TWO_STAGE = 0

APP_SRCS = main sound chain
EXTRA_CFLAGS += -DFLIP_CHAIN=1
APP_OBJS1 = $(APP_SRCS:%=$(OBJDIR)/app/%.o)
APP_OBJS2 =

include ../buildinc.make

APP_CFLAGS += -std=c99 -pedantic
APP_CFLAGS += -I$(SYSDIR)
