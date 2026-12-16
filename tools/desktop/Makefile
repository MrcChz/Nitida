CORE := ../../app/src/main/cpp/nitida
CXXFLAGS := -O3 -march=native -std=c++17 -Wall -Wextra -pthread -I$(CORE)
SRC := main.cpp dng.cpp $(CORE)/align.cpp $(CORE)/align_merge.cpp $(CORE)/finish.cpp $(CORE)/superres.cpp

nitida-desktop: $(SRC) $(CORE)/*.h dng.h
	$(CXX) $(CXXFLAGS) -o $@ $(SRC)

CORE_SRC := $(CORE)/align.cpp $(CORE)/align_merge.cpp $(CORE)/finish.cpp $(CORE)/superres.cpp

nitida-synth: synth.cpp $(CORE_SRC) $(CORE)/*.h
	$(CXX) $(CXXFLAGS) -o $@ synth.cpp $(CORE_SRC)

nitida-distfit: distfit.cpp
	$(CXX) $(CXXFLAGS) -o $@ distfit.cpp

clean:
	rm -f nitida-desktop nitida-synth nitida-distfit nitida-android

# Same tool for the phone's CPU (timings on the device: adb push, run from /data/local/tmp).
NDK ?= $(lastword $(sort $(wildcard $(HOME)/Android/sdk/ndk/*)))
ANDROID_CXX := $(NDK)/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android29-clang++
nitida-android: $(SRC) $(CORE)/*.h dng.h
	$(ANDROID_CXX) -O3 -ffast-math -std=c++17 -Wall -Wextra -static-libstdc++ -I$(CORE) -o $@ $(SRC)
