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
	rm -f nitida-desktop nitida-synth nitida-distfit
