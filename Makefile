RACK_DIR ?= ../..

include $(RACK_DIR)/arch.mk

FLAGS += -DDEEPSYNTH_OSS_EDITION -Isrc/core
EXTRA_CXXFLAGS += -std=c++17
ifdef ARCH_MAC
	EXTRA_FLAGS += -mmacosx-version-min=11.0
endif
LDFLAGS += -lcurl

SOURCES += $(wildcard src/*.cpp src/core/*.cpp src/modules/*.cpp)

DISTRIBUTABLES += res
DISTRIBUTABLES += $(wildcard LICENSE* README.md)

include $(RACK_DIR)/plugin.mk
