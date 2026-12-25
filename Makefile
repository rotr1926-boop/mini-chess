CC ?= cc
CFLAGS ?= -O2 -g -std=c11 -Wall -Wextra -Wpedantic -pthread
CPPFLAGS ?= -D_POSIX_C_SOURCE=200809L -Isrc
LDFLAGS ?= -pthread

BUILD_DIR := build
BIN := mini-chess

CORE_SRC := src/attacks.c src/zobrist.c src/board.c src/movegen.c src/eval.c src/tt.c src/search.c
ENGINE_SRC := $(CORE_SRC) src/uci.c src/main.c
HEADERS := $(wildcard src/*.h)

ENGINE_OBJ := $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(ENGINE_SRC))

.PHONY: all clean test test-san test-tsan perft perft-deep bench

all: $(BIN)

$(BIN): $(ENGINE_OBJ)
	$(CC) $(CFLAGS) $(ENGINE_OBJ) -o $@ $(LDFLAGS)

$(BUILD_DIR)/%.o: src/%.c $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/unit_tests: tests/unit_tests.c $(CORE_SRC) $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/unit_tests.c $(CORE_SRC) -o $@ $(LDFLAGS)

$(BUILD_DIR)/perft_tests: tests/perft_tests.c $(CORE_SRC) $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/perft_tests.c $(CORE_SRC) -o $@ $(LDFLAGS)

# --- sanitizer builds (ASan + UBSan) --------------------------------------
SAN_DIR := $(BUILD_DIR)/san
SAN_FLAGS := -O1 -g -std=c11 -Wall -Wextra -Wpedantic -pthread \
             -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
SAN_ENV := ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1

$(SAN_DIR)/mini-chess: $(ENGINE_SRC) $(HEADERS) | $(SAN_DIR)
	$(CC) $(CPPFLAGS) $(SAN_FLAGS) $(ENGINE_SRC) -o $@ $(LDFLAGS)

$(SAN_DIR)/unit_tests: tests/unit_tests.c $(CORE_SRC) $(HEADERS) | $(SAN_DIR)
	$(CC) $(CPPFLAGS) $(SAN_FLAGS) tests/unit_tests.c $(CORE_SRC) -o $@ $(LDFLAGS)

$(SAN_DIR)/perft_tests: tests/perft_tests.c $(CORE_SRC) $(HEADERS) | $(SAN_DIR)
	$(CC) $(CPPFLAGS) $(SAN_FLAGS) tests/perft_tests.c $(CORE_SRC) -o $@ $(LDFLAGS)

$(SAN_DIR):
	mkdir -p $(SAN_DIR)

# --- ThreadSanitizer build (optional target) ------------------------------
TSAN_DIR := $(BUILD_DIR)/tsan
TSAN_FLAGS := -O1 -g -std=c11 -Wall -Wextra -Wpedantic -pthread \
              -fsanitize=thread -fno-omit-frame-pointer

$(TSAN_DIR)/mini-chess: $(ENGINE_SRC) $(HEADERS) | $(TSAN_DIR)
	$(CC) $(CPPFLAGS) $(TSAN_FLAGS) $(ENGINE_SRC) -o $@ $(LDFLAGS)

$(TSAN_DIR)/unit_tests: tests/unit_tests.c $(CORE_SRC) $(HEADERS) | $(TSAN_DIR)
	$(CC) $(CPPFLAGS) $(TSAN_FLAGS) tests/unit_tests.c $(CORE_SRC) -o $@ $(LDFLAGS)

$(TSAN_DIR)/perft_tests: tests/perft_tests.c $(CORE_SRC) $(HEADERS) | $(TSAN_DIR)
	$(CC) $(CPPFLAGS) $(TSAN_FLAGS) tests/perft_tests.c $(CORE_SRC) -o $@ $(LDFLAGS)

$(TSAN_DIR):
	mkdir -p $(TSAN_DIR)

# --- targets --------------------------------------------------------------
perft: $(BUILD_DIR)/perft_tests
	./$(BUILD_DIR)/perft_tests

perft-deep: $(BUILD_DIR)/perft_tests
	./$(BUILD_DIR)/perft_tests --deep

test: $(BIN) $(BUILD_DIR)/unit_tests $(BUILD_DIR)/perft_tests
	./$(BUILD_DIR)/unit_tests
	./$(BUILD_DIR)/perft_tests
	MINI_CHESS_BIN=./$(BIN) python3 tests/uci_tests.py

test-san: $(SAN_DIR)/mini-chess $(SAN_DIR)/unit_tests $(SAN_DIR)/perft_tests
	$(SAN_ENV) ./$(SAN_DIR)/unit_tests
	$(SAN_ENV) ./$(SAN_DIR)/perft_tests --san
	$(SAN_ENV) MINI_CHESS_BIN=./$(SAN_DIR)/mini-chess python3 tests/uci_tests.py

test-tsan: $(TSAN_DIR)/mini-chess $(TSAN_DIR)/unit_tests $(TSAN_DIR)/perft_tests
	./$(TSAN_DIR)/unit_tests
	./$(TSAN_DIR)/perft_tests --quick
	TSAN_OPTIONS=halt_on_error=1 MINI_CHESS_BIN=./$(TSAN_DIR)/mini-chess timeout 120 python3 tests/uci_tests.py

bench: $(BIN)
	MINI_CHESS_BIN=./$(BIN) python3 tools/benchmark.py

clean:
	rm -rf $(BUILD_DIR) $(BIN)
