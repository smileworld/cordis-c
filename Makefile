# cordis-c Makefile (GCC / Clang / MinGW make)
CC ?= cc
AR ?= ar
CFLAGS ?= -std=c11 -Wall -Wextra -Wpedantic -O2
CPPFLAGS ?= -Iinclude -Isrc
BUILD_DIR ?= build
EXEEXT ?=
MKDIR ?= mkdir -p
RM ?= rm -rf

LIB_SOURCES := src/context.c src/events.c src/fiber.c src/service.c src/component.c
LIB_OBJECTS := $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(LIB_SOURCES))
LIB := $(BUILD_DIR)/libcordis.a

.PHONY: all lib test examples clean

all: lib examples

lib: $(LIB)

$(BUILD_DIR):
	$(MKDIR) $(BUILD_DIR)

$(BUILD_DIR)/%.o: src/%.c | $(BUILD_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(LIB): $(LIB_OBJECTS)
	$(AR) rcs $@ $^

test: $(BUILD_DIR)/cordis_tests$(EXEEXT)
	./$(BUILD_DIR)/cordis_tests$(EXEEXT)

$(BUILD_DIR)/cordis_tests$(EXEEXT): tests/test_main.c $(LIB) | $(BUILD_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(LIB) -o $@

examples: $(BUILD_DIR)/basic$(EXEEXT)

$(BUILD_DIR)/basic$(EXEEXT): examples/basic.c $(LIB) | $(BUILD_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) $< $(LIB) -o $@

clean:
	$(RM) $(BUILD_DIR)
