CC ?= cc
CFLAGS ?= -O2 -g -std=c11 -Wall -Wextra -Wpedantic -pthread
CPPFLAGS ?= -D_POSIX_C_SOURCE=200809L -Isrc
PIECES_DIR := $(CURDIR)/assets/pieces
CPPFLAGS += -DMC_PIECES_DIR=\"$(PIECES_DIR)\"
LDFLAGS ?= -pthread
PKG_CONFIG ?= pkg-config

# SDL2 + SDL2_ttf + SDL2_image are only needed for the optional graphical front end.
SDL_CFLAGS := $(shell $(PKG_CONFIG) --cflags sdl2 SDL2_ttf SDL2_image 2>/dev/null)
SDL_LIBS := $(shell $(PKG_CONFIG) --libs sdl2 SDL2_ttf SDL2_image 2>/dev/null)

BUILD_DIR := build
BIN := mini-chess
GUI_BIN := mini-chess-gui

# Shared rules core: linked by both the engine and the GUI.
CORE_SRC := src/attacks.c src/zobrist.c src/board.c src/movegen.c
SEARCH_SRC := src/eval.c src/tt.c src/search.c
ENGINE_SRC := $(CORE_SRC) $(SEARCH_SRC) src/uci.c src/main.c
GUI_SRC := src/gui.c src/gui_logic.c src/gui_engine.c
HEADERS := $(wildcard src/*.h)

CORE_OBJ := $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(CORE_SRC))
SEARCH_OBJ := $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(SEARCH_SRC))
ENGINE_OBJ := $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(ENGINE_SRC))
GUI_OBJ := $(patsubst src/%.c,$(BUILD_DIR)/gui/%.o,$(GUI_SRC))
CORE_LIB := $(BUILD_DIR)/libchesscore.a

.PHONY: all gui clean test test-san test-tsan perft perft-deep bench help

all: $(BIN)

help:
	@echo "mini-chess build targets:"
	@echo "  make / make all   build the UCI engine ./$(BIN)"
	@echo "  make gui          build the graphical app ./$(GUI_BIN) (needs SDL2, SDL2_ttf, SDL2_image)"
	@echo "  make test         engine tests + GUI logic tests + GUI integration tests"
	@echo "  make perft        standalone perft suite"
	@echo "  make perft-deep   deep perft suite (slow)"
	@echo "  make test-san     all tests under AddressSanitizer + UndefinedBehaviorSanitizer"
	@echo "  make test-tsan    ThreadSanitizer engine tests (optional)"
	@echo "  make bench        search/tactics benchmark"
	@echo "  make clean        remove build artifacts and binaries"

# --- engine ---------------------------------------------------------------
$(BIN): $(ENGINE_OBJ) | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(ENGINE_OBJ) -o $@ $(LDFLAGS)

$(CORE_LIB): $(CORE_OBJ) | $(BUILD_DIR)
	ar rcs $@ $(CORE_OBJ)

$(BUILD_DIR)/%.o: src/%.c $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# --- graphical front end (SDL2 + SDL2_ttf + SDL2_image) --------------------
gui: $(GUI_BIN)

$(GUI_BIN): $(GUI_OBJ) $(CORE_LIB) | $(BUILD_DIR)
	@if [ -z "$(SDL_LIBS)" ]; then \
		echo "error: SDL2, SDL2_ttf and SDL2_image are required for 'make gui'."; \
		echo "       install them with your package manager (e.g. libsdl2-dev libsdl2-ttf-dev libsdl2-image-dev on Debian/Ubuntu, sdl2 sdl2_ttf sdl2_image on Arch)."; \
		exit 1; \
	fi
	$(CC) $(CFLAGS) $(GUI_OBJ) $(CORE_LIB) -o $@ $(LDFLAGS) $(SDL_LIBS) -lm

$(BUILD_DIR)/gui/%.o: src/%.c $(HEADERS) | $(BUILD_DIR)/gui
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SDL_CFLAGS) -c $< -o $@

$(BUILD_DIR)/gui:
	mkdir -p $(BUILD_DIR)/gui

# --- tests ----------------------------------------------------------------
$(BUILD_DIR)/unit_tests: tests/unit_tests.c $(CORE_SRC) $(SEARCH_SRC) $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/unit_tests.c $(CORE_SRC) $(SEARCH_SRC) -o $@ $(LDFLAGS)

$(BUILD_DIR)/perft_tests: tests/perft_tests.c $(CORE_SRC) $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/perft_tests.c $(CORE_SRC) -o $@ $(LDFLAGS)

$(BUILD_DIR)/gui_logic_tests: tests/gui_logic_tests.c src/gui_logic.c src/gui_engine.c $(CORE_LIB) $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/gui_logic_tests.c src/gui_logic.c src/gui_engine.c $(CORE_LIB) -o $@ $(LDFLAGS)

# --- sanitizer builds (ASan + UBSan) --------------------------------------
SAN_DIR := $(BUILD_DIR)/san
SAN_FLAGS := -O1 -g -std=c11 -Wall -Wextra -Wpedantic -pthread \
             -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
SAN_ENV := ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1

$(SAN_DIR)/mini-chess: $(ENGINE_SRC) $(HEADERS) | $(SAN_DIR)
	$(CC) $(CPPFLAGS) $(SAN_FLAGS) $(ENGINE_SRC) -o $@ $(LDFLAGS)

$(SAN_DIR)/mini-chess-gui: $(GUI_SRC) $(CORE_SRC) $(HEADERS) | $(SAN_DIR)
	$(CC) $(CPPFLAGS) $(SAN_FLAGS) $(SDL_CFLAGS) $(GUI_SRC) $(CORE_SRC) -o $@ $(LDFLAGS) $(SDL_LIBS) -lm

$(SAN_DIR)/unit_tests: tests/unit_tests.c $(CORE_SRC) $(SEARCH_SRC) $(HEADERS) | $(SAN_DIR)
	$(CC) $(CPPFLAGS) $(SAN_FLAGS) tests/unit_tests.c $(CORE_SRC) $(SEARCH_SRC) -o $@ $(LDFLAGS)

$(SAN_DIR)/perft_tests: tests/perft_tests.c $(CORE_SRC) $(HEADERS) | $(SAN_DIR)
	$(CC) $(CPPFLAGS) $(SAN_FLAGS) tests/perft_tests.c $(CORE_SRC) -o $@ $(LDFLAGS)

$(SAN_DIR)/gui_logic_tests: tests/gui_logic_tests.c src/gui_logic.c src/gui_engine.c $(CORE_SRC) $(HEADERS) | $(SAN_DIR)
	$(CC) $(CPPFLAGS) $(SAN_FLAGS) tests/gui_logic_tests.c src/gui_logic.c src/gui_engine.c $(CORE_SRC) -o $@ $(LDFLAGS)

$(SAN_DIR):
	mkdir -p $(SAN_DIR)

# --- ThreadSanitizer build (optional target) ------------------------------
TSAN_DIR := $(BUILD_DIR)/tsan
TSAN_FLAGS := -O1 -g -std=c11 -Wall -Wextra -Wpedantic -pthread \
              -fsanitize=thread -fno-omit-frame-pointer

$(TSAN_DIR)/mini-chess: $(ENGINE_SRC) $(HEADERS) | $(TSAN_DIR)
	$(CC) $(CPPFLAGS) $(TSAN_FLAGS) $(ENGINE_SRC) -o $@ $(LDFLAGS)

$(TSAN_DIR)/unit_tests: tests/unit_tests.c $(CORE_SRC) $(SEARCH_SRC) $(HEADERS) | $(TSAN_DIR)
	$(CC) $(CPPFLAGS) $(TSAN_FLAGS) tests/unit_tests.c $(CORE_SRC) $(SEARCH_SRC) -o $@ $(LDFLAGS)

$(TSAN_DIR)/perft_tests: tests/perft_tests.c $(CORE_SRC) $(HEADERS) | $(TSAN_DIR)
	$(CC) $(CPPFLAGS) $(TSAN_FLAGS) tests/perft_tests.c $(CORE_SRC) -o $@ $(LDFLAGS)

$(TSAN_DIR):
	mkdir -p $(TSAN_DIR)

# --- targets --------------------------------------------------------------
perft: $(BUILD_DIR)/perft_tests
	./$(BUILD_DIR)/perft_tests

perft-deep: $(BUILD_DIR)/perft_tests
	./$(BUILD_DIR)/perft_tests --deep

test: $(BIN) $(GUI_BIN) $(BUILD_DIR)/unit_tests $(BUILD_DIR)/perft_tests $(BUILD_DIR)/gui_logic_tests
	./$(BUILD_DIR)/unit_tests
	./$(BUILD_DIR)/perft_tests
	MINI_CHESS_BIN=./$(BIN) python3 tests/uci_tests.py
	./$(BUILD_DIR)/gui_logic_tests
	MINI_CHESS_GUI=./$(GUI_BIN) MINI_CHESS_BIN=./$(BIN) python3 tests/gui_tests.py

test-san: $(SAN_DIR)/mini-chess $(SAN_DIR)/mini-chess-gui $(SAN_DIR)/unit_tests $(SAN_DIR)/perft_tests $(SAN_DIR)/gui_logic_tests
	$(SAN_ENV) ./$(SAN_DIR)/unit_tests
	$(SAN_ENV) ./$(SAN_DIR)/perft_tests --san
	$(SAN_ENV) MINI_CHESS_BIN=./$(SAN_DIR)/mini-chess python3 tests/uci_tests.py
	$(SAN_ENV) MINI_CHESS_BIN=./$(SAN_DIR)/mini-chess ./$(SAN_DIR)/gui_logic_tests
	$(SAN_ENV) MINI_CHESS_GUI=./$(SAN_DIR)/mini-chess-gui MINI_CHESS_BIN=./$(SAN_DIR)/mini-chess python3 tests/gui_tests.py

test-tsan: $(TSAN_DIR)/mini-chess $(TSAN_DIR)/unit_tests $(TSAN_DIR)/perft_tests
	./$(TSAN_DIR)/unit_tests
	./$(TSAN_DIR)/perft_tests --quick
	TSAN_OPTIONS=halt_on_error=1 MINI_CHESS_BIN=./$(TSAN_DIR)/mini-chess timeout 120 python3 tests/uci_tests.py

bench: $(BIN)
	MINI_CHESS_BIN=./$(BIN) python3 tools/benchmark.py

clean:
	rm -rf $(BUILD_DIR) $(BIN) $(GUI_BIN)
