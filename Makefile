CXX := g++
CC := gcc
CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -Wpedantic -Iinclude -MMD -MP
TARGET := os_project2
SOURCES := $(wildcard src/*.cpp)
OBJECTS := $(patsubst src/%.cpp,build/%.o,$(SOURCES))
EXPS := build/exp1_fork_memory build/exp2_lost_eof build/exp3_big_pipe
LIB_OBJECTS := build/numeric.o build/protocol.o

.PHONY: all test clean experiments run-experiments

all: $(TARGET)

$(TARGET): $(OBJECTS)
	$(CXX) $(CXXFLAGS) $^ -o $@

build/%.o: src/%.cpp | build
	$(CXX) $(CXXFLAGS) -c $< -o $@

build:
	mkdir -p build

build/unit_tests: tests/unit_tests.cpp $(LIB_OBJECTS) | build
	$(CXX) $(CXXFLAGS) $^ -o $@

build/forkshim.so: tests/forkshim.c | build
	$(CC) -O2 -Wall -fPIC -shared $< -o $@ -ldl

test: all build/unit_tests build/forkshim.so experiments
	./build/unit_tests
	python3 tests/run_tests.py

experiments: $(EXPS)

build/exp%: experiments/exp%.cpp | build
	$(CXX) -std=c++17 -O2 -Wall -Wextra -pthread $< -o $@

run-experiments: experiments
	@for e in $(EXPS); do echo "== $$e"; timeout 30 $$e; done

clean:
	rm -rf build $(TARGET)

-include $(OBJECTS:.o=.d)
