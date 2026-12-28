RACK_DIR ?= /tmp/Rack-SDK
SOURCES += Carbon.cpp
ifeq ($(shell uname -s),Darwin)
CXX := /usr/bin/clang++
SDK := $(shell xcrun --show-sdk-path)
EXTRA_CXXFLAGS += -isysroot $(SDK) -isystem $(SDK)/usr/include/c++/v1
endif
include $(RACK_DIR)/plugin.mk
