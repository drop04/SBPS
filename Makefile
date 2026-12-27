BUILD ?= build
CMAKE_FLAGS ?= -DCMAKE_BUILD_TYPE=Release

.PHONY: all compress test clean
all: compress

compress:
	cmake -S . -B $(BUILD) $(CMAKE_FLAGS)
	cmake --build $(BUILD) --target compress --parallel 4
	cmake -E copy_if_different $(BUILD)/compress ./compress

test: compress
	cmake --build $(BUILD) --target stress_test --parallel 4
	cd $(BUILD) && ctest --output-on-failure

clean:
	cmake -E remove -f ./compress
	if test -f $(BUILD)/CMakeCache.txt; then cmake --build $(BUILD) --target clean; fi
