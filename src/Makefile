NAME = OniOnBSC
FILES_DSP = Plugin.cpp AudioFile.cpp MidiFile.cpp Preferences.cpp
FILES_UI = Editor.cpp
DPF_PATH = ../third_party/DPF
DPF_TARGET_DIR = ../bin
DPF_BUILD_DIR = ../build
export USE_FILE_BROWSER = true
include $(DPF_PATH)/Makefile.plugins.mk
BUILD_CXX_FLAGS += -std=c++17 -fno-finite-math-only
ifeq ($(WINDOWS),true)
LINK_FLAGS += -static -lole32 -luuid -lcomctl32
else
LINK_FLAGS += -pthread
endif
