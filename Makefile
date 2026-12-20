CXX ?= c++
CXXFLAGS ?= -O2
CXXFLAGS += -std=c++17
SDL_CFLAGS := $(shell pkg-config --cflags sdl2)
SDL_LIBS := $(shell pkg-config --libs sdl2)

all: nc1020

nc1020: main.cpp nc1020.cpp nc1020.h
	$(CXX) $(CXXFLAGS) $(SDL_CFLAGS) -o $@ main.cpp nc1020.cpp $(SDL_LIBS)

build/headless: tools/headless.cpp nc1020.cpp nc1020.h
	@mkdir -p build
	$(CXX) $(CXXFLAGS) -o $@ tools/headless.cpp nc1020.cpp

build/cpu_test: tests/cpu_test.cpp nc1020.cpp nc1020.h
	@mkdir -p build
	$(CXX) $(CXXFLAGS) -DNC1020_CPU_TEST -o $@ tests/cpu_test.cpp nc1020.cpp

test:
	tests/run.sh

clean:
	rm -rf build nc1020

.PHONY: all test clean
