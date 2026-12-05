CXX := g++
CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -Wpedantic -Iinclude -MMD -MP
TARGET := os_project2
SOURCES := $(wildcard src/*.cpp)
OBJECTS := $(patsubst src/%.cpp,build/%.o,$(SOURCES))
LIB_OBJECTS := $(filter-out build/main.o,$(OBJECTS))
UNIT_TEST := build/unit_algorithms
EXPERIMENTS := $(patsubst experiments/%.cpp,experiments/bin/%,$(wildcard experiments/*.cpp))

.PHONY: all test unit e2e experiments clean

all: $(TARGET)

$(TARGET): $(OBJECTS)
	$(CXX) $(CXXFLAGS) $^ -o $@

build/%.o: src/%.cpp | build
	$(CXX) $(CXXFLAGS) -c $< -o $@

build:
	mkdir -p build

$(UNIT_TEST): tests/unit_algorithms.cpp $(LIB_OBJECTS) | build
	$(CXX) $(CXXFLAGS) $< $(LIB_OBJECTS) -o $@

unit: $(UNIT_TEST)
	./$(UNIT_TEST)

e2e: all
	python3 tests/run_tests.py

# Runs unit tests and the end-to-end suite; fails with a non-zero code on any failure.
test: unit e2e

# Small standalone programs for the LEARNING.md experiments (not part of `make`).
experiments: $(EXPERIMENTS)

experiments/bin/%: experiments/%.cpp
	mkdir -p experiments/bin
	$(CXX) -std=c++17 -O2 -Wall -Wextra $< -o $@

clean:
	rm -rf build $(TARGET) experiments/bin

# Automatically rebuild files when their included headers change.
-include $(OBJECTS:.o=.d)
