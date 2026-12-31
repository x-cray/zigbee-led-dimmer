# Host tests: the firmware's own source files, built for this computer against a mocked
# ESP-IDF and a mocked Zigbee library, and run with Unity (the copy that comes with ESP-IDF).
#
#   make                     build and run every test
#   make ARGS="cut-off"      only tests with that word in their name, tags or file
#   make ARGS="-v dimmer"    also print the firmware's log of each test
#   make ARGS=-l             list the tests
#   make all                 build only
#   make BUILD=build/san EXTRA_CFLAGS="-fsanitize=address,undefined"
#                            the same tests with the compiler's memory and undefined-behaviour checks
#   make clean

IDF_PATH ?= $(HOME)/esp/esp-idf
ROOT     := ../..
UNITY    := $(IDF_PATH)/components/unity/unity/src
ZIGBEE   := $(ROOT)/managed_components/espressif__esp-zigbee-lib/include
BUILD    := build

ifeq ($(wildcard $(UNITY)/unity.c),)
$(error Unity not found in $(IDF_PATH). Set IDF_PATH to your ESP-IDF folder)
endif
ifeq ($(wildcard $(ZIGBEE)/esp_zigbee.h),)
$(error The Zigbee library's headers are missing. Run "idf.py reconfigure" in the project folder once; it fetches them into managed_components)
endif

CFLAGS := -std=gnu17 -g -O1 -Wall -Wextra -Wno-unused-parameter -pthread -DUNITY_INCLUDE_CONFIG_H \
          -I. -Imock -Imock/include -I../cases -I$(ROOT)/main -I$(ZIGBEE) -I$(UNITY) $(EXTRA_CFLAGS)

FIRMWARE := main.c dimmer.c battery.c board.c zb_log.c
SOURCES  := runner.c port_host.c $(wildcard mock/*.c) $(wildcard test_*.c) $(wildcard ../cases/test_*.c) \
            $(FIRMWARE) unity.c
OBJECTS  := $(addprefix $(BUILD)/,$(notdir $(SOURCES:.c=.o)))

vpath %.c . mock ../cases $(ROOT)/main $(UNITY)

.PHONY: test all clean
test: $(BUILD)/host_tests
	@$(BUILD)/host_tests $(ARGS)

all: $(BUILD)/host_tests

$(BUILD)/host_tests: $(OBJECTS)
	$(CC) $(CFLAGS) $^ -lm -o $@

$(BUILD)/%.o: %.c | $(BUILD)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD):
	mkdir -p $@

clean:
	rm -rf $(BUILD)

-include $(OBJECTS:.o=.d)
