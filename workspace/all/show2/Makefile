###########################################################

ifeq (,$(PLATFORM))
PLATFORM=$(UNION_PLATFORM)
endif

ifeq (,$(PLATFORM))
	$(error please specify PLATFORM, eg. PLATFORM=trimui make)
endif

ifeq (,$(CROSS_COMPILE))
	$(error missing CROSS_COMPILE for this toolchain)
endif

###########################################################

include ../../$(PLATFORM)/platform/Makefile.env
SDL?=SDL

###########################################################

TARGET = show2
PRODUCT = $(TARGET).elf

CXX = $(CROSS_COMPILE)g++
CC = $(CROSS_COMPILE)gcc
CXXFLAGS = -Os -Wall -std=c++17 -I../common
LDFLAGS = -lSDL2 -lSDL2_image -lSDL2_ttf -lpthread -lrt -ldl -Wl,--gc-sections -s

all:
	mkdir -p build/$(PLATFORM)
	$(CC) -Os -Wall -std=gnu99 -c ../common/text_thai.c -o build/$(PLATFORM)/text_thai.o
	$(CXX) $(CXXFLAGS) $(TARGET).cpp build/$(PLATFORM)/text_thai.o -o build/$(PLATFORM)/$(PRODUCT) $(LDFLAGS)

clean:
	rm -rf build/$(PLATFORM)/$(PRODUCT)