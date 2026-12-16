CXX ?= clang++
CXXFLAGS = -std=c++20 -O3 -Wall -Wextra -Wpedantic -march=native -Iinclude
BIN_DIR = bin
BUILD_DIR = build
RESULTS_DIR = results

SOURCES_LIB = src/MapOrderBook.cpp src/FastOrderBook.cpp src/Simulation.cpp
OBJECTS_LIB = $(patsubst src/%.cpp, $(BUILD_DIR)/%.o, $(SOURCES_LIB))

TARGET_TEST = $(BIN_DIR)/test_order_book
TARGET_BENCHMARK = $(BIN_DIR)/benchmark_order_book
TARGET_SIM = $(BIN_DIR)/run_simulation

.PHONY: all clean test benchmark sim plot dirs

all: dirs $(TARGET_TEST) $(TARGET_BENCHMARK) $(TARGET_SIM)

dirs:
	@mkdir -p $(BIN_DIR) $(BUILD_DIR) $(RESULTS_DIR)

$(BUILD_DIR)/%.o: src/%.cpp | dirs
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(TARGET_TEST): tests/test_order_book.cpp $(OBJECTS_LIB) | dirs
	$(CXX) $(CXXFLAGS) tests/test_order_book.cpp $(OBJECTS_LIB) -o $@

$(TARGET_BENCHMARK): benchmarks/benchmark_order_book.cpp $(OBJECTS_LIB) | dirs
	$(CXX) $(CXXFLAGS) benchmarks/benchmark_order_book.cpp $(OBJECTS_LIB) -o $@

$(TARGET_SIM): sim/run_simulation.cpp $(OBJECTS_LIB) | dirs
	$(CXX) $(CXXFLAGS) sim/run_simulation.cpp $(OBJECTS_LIB) -o $@

test: $(TARGET_TEST)
	@echo "Running unit tests..."
	@./$(TARGET_TEST)

benchmark: $(TARGET_BENCHMARK)
	@echo "Running order book benchmark (3,000,000 orders, 5 throughput repetitions)..."
	@./$(TARGET_BENCHMARK) 3000000 5

sim: $(TARGET_SIM)
	@echo "Running market making simulation (20,000 steps, 500 Monte Carlo paths)..."
	@./$(TARGET_SIM) 20000 500

plot: sim
	@echo "Generating visualization plots..."
	@python3 scripts/plot_results.py

clean:
	rm -rf $(BIN_DIR) $(BUILD_DIR)
