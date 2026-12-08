PLUGIN_ID  := com.atmanactive.linuxmidi
BUNDLE     := $(PLUGIN_ID).sdPlugin
BIN        := opendeck-linux-midi
BUILD      := build

CC         ?= cc
CFLAGS     ?= -O2 -pipe
CFLAGS     += -std=c11 -D_GNU_SOURCE -Wall -Wextra -Wshadow -fno-plt \
              $(shell pkg-config --cflags alsa)
LDFLAGS    += -Wl,-O1,--as-needed,--gc-sections -s
LDLIBS     += $(shell pkg-config --libs alsa)

SRC        := src/main.c src/ws.c src/json.c src/midi.c src/plugin.c
OBJ        := $(SRC:src/%.c=$(BUILD)/%.o)

# Native OpenDeck install; the Flatpak build reads plugins from
# ~/.var/app/me.amankhanna.opendeck/config/opendeck/plugins instead.
PLUGINS_DIR ?= $(HOME)/.config/opendeck/plugins

.PHONY: all bundle install uninstall zip clean test

all: bundle

$(BUILD)/%.o: src/%.c src/*.h | $(BUILD)
	$(CC) $(CFLAGS) -ffunction-sections -fdata-sections -c -o $@ $<

$(BUILD)/$(BIN): $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(BUILD):
	mkdir -p $@

bundle: $(BUILD)/$(BIN)
	rm -rf $(BUILD)/$(BUNDLE)
	cp -r plugin $(BUILD)/$(BUNDLE)
	cp $(BUILD)/$(BIN) $(BUILD)/$(BUNDLE)/$(BIN)

zip: bundle
	cd $(BUILD) && rm -f $(PLUGIN_ID).zip && zip -qr $(PLUGIN_ID).zip $(BUNDLE)

install: bundle
	mkdir -p $(PLUGINS_DIR)
	rm -rf $(PLUGINS_DIR)/$(BUNDLE)
	cp -r $(BUILD)/$(BUNDLE) $(PLUGINS_DIR)/
	@echo "Installed to $(PLUGINS_DIR)/$(BUNDLE). Restart OpenDeck to load it."

uninstall:
	rm -rf $(PLUGINS_DIR)/$(BUNDLE)

$(BUILD)/seqsrc: tests/seqsrc.c | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $< $(LDLIBS)

test: $(BUILD)/$(BIN) $(BUILD)/seqsrc
	python3 -I tests/fake_opendeck.py $(BUILD)/$(BIN) $(BUILD)/seqsrc

clean:
	rm -rf $(BUILD)
