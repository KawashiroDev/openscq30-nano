# Host tests: framing and DRC (test_proto), every model against OpenSCQ30's own device tests
# (test_device), and the Soundcore conversation against a simulated headset (test_link). The Bluetooth
# transport under it is tested in NanoApps (tools/test_bt_link.py).
CC      ?= cc
CFLAGS  ?= -std=c99 -Wall -Wextra -O1 -g
SAN     ?= -fsanitize=address,undefined
OUT     := build
DEVICE  := proto/scq_device.c proto/scq_models.c proto/scq_presets.c proto/scq_proto.c

.PHONY: test ui fixtures cases presets clean
test: $(OUT)/test_proto $(OUT)/test_device $(OUT)/test_link
	$(OUT)/test_proto
	$(OUT)/test_device
	$(OUT)/test_link

$(OUT)/test_proto: tests/test_proto.c proto/scq_proto.c proto/scq_proto.h tests/fixtures_a3955.h | $(OUT)
	$(CC) $(CFLAGS) $(SAN) -Iproto -Itests tests/test_proto.c proto/scq_proto.c -lm -o $@

$(OUT)/test_device: tests/test_device.c tests/openscq30_cases.c tests/test_cases.h $(DEVICE) $(wildcard proto/*.h) | $(OUT)
	$(CC) $(CFLAGS) $(SAN) -Iproto -Itests tests/test_device.c tests/openscq30_cases.c $(DEVICE) -lm -o $@

$(OUT)/test_link: tests/test_link.c tests/openscq30_cases.c proto/scq_link.c $(DEVICE) $(wildcard proto/*.h) tests/fixtures_a3955.h | $(OUT)
	$(CC) $(CFLAGS) $(SAN) -Iproto -Itests tests/test_link.c tests/openscq30_cases.c proto/scq_link.c $(DEVICE) -lm -o $@

$(OUT):
	mkdir -p $@

# The app itself on a PC (tests/test_ui.c): NanoApps' LVGL, built for the host from the checkout
# install.sh makes. Screenshots go to build/ui/<model>/.
NANOAPPS ?= .nanoapps
LV       := $(NANOAPPS)/lvgl
LV_DIRS  := core display draw font indev layouts misc others stdlib themes tick widgets debugging
LV_SRCS   = $(foreach d,$(LV_DIRS),$(wildcard $(LV)/src/$(d)/*.c $(LV)/src/$(d)/*/*.c $(LV)/src/$(d)/*/*/*.c $(LV)/src/$(d)/*/*/*/*.c)) \
            $(LV)/src/lv_init.c $(LV)/src/osal/lv_os.c $(LV)/src/osal/lv_os_none.c $(LV)/src/libs/bin_decoder/lv_bin_decoder.c
LV_OBJS   = $(patsubst $(LV)/src/%.c,$(OUT)/lvgl/%.o,$(LV_SRCS))
LV_FLAGS := -DHB_LV_SURFACE_APP -DHB_LV_RELOC -DLV_CONF_INCLUDE_SIMPLE '-DLV_CONF_PATH="$(abspath $(NANOAPPS))/sdk/lv_conf.h"' \
            -I$(LV) -I$(LV)/include -I$(LV)/src -I$(NANOAPPS)/sdk
UI_MODELS = $(shell grep -o '"[AD][0-9]\{4\}C\?"' tests/openscq30_cases.c | sort -u | tr -d '"')

ui: $(OUT)/test_ui
	@fail=0; for m in $(UI_MODELS); do $(OUT)/test_ui $$m $(OUT)/ui/$$m > $(OUT)/ui-$$m.log 2>&1 || { fail=1; cat $(OUT)/ui-$$m.log; }; \
	  tail -1 $(OUT)/ui-$$m.log; done; exit $$fail

$(OUT)/test_ui: tests/test_ui.c app/openscq30/scq_app.c tests/openscq30_cases.c proto/scq_link.c $(DEVICE) $(wildcard proto/*.h) $(OUT)/lvgl/liblvgl.a
	$(CC) -std=gnu11 -O1 -g $(SAN) -Wall -Wno-unused-function $(LV_FLAGS) -Iproto -Itests -Iapp/openscq30 \
	    tests/test_ui.c tests/openscq30_cases.c proto/scq_link.c $(DEVICE) $(OUT)/lvgl/liblvgl.a -lm -o $@

$(OUT)/lvgl/liblvgl.a: $(LV_OBJS)
	@test -d $(LV) || { echo "no $(LV): run ./install.sh --build-only first (it fetches NanoApps)"; exit 1; }
	ar rcs $@ $^

$(OUT)/lvgl/%.o: $(LV)/src/%.c
	@mkdir -p $(dir $@)
	@$(CC) -c -O1 -g -w $(LV_FLAGS) $< -o $@

# Regenerate what comes from an OpenSCQ30 checkout: make fixtures cases presets OPENSCQ30=/path/to/OpenSCQ30
fixtures:
	python3 tools/extract_fixtures.py $(OPENSCQ30)/lib/src/devices/soundcore/a3955.rs > tests/fixtures_a3955.h
cases:
	python3 tools/extract_tests.py $(OPENSCQ30) > tests/openscq30_cases.c
presets:
	python3 tools/extract_presets.py $(OPENSCQ30) > proto/scq_presets.c

clean:
	rm -rf $(OUT) .nanoapps/apps/openscq30/build
