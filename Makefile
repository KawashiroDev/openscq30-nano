# Host tests: the P40i protocol against OpenSCQ30's packets, and the Soundcore conversation against a
# simulated headset. (The Bluetooth transport under it is tested in NanoApps: tools/test_bt_link.py.)
CC      ?= cc
CFLAGS  ?= -std=c99 -Wall -Wextra -O1 -g
SAN     ?= -fsanitize=address,undefined
OUT     := build

.PHONY: test fixtures clean
test: $(OUT)/test_proto $(OUT)/test_link
	$(OUT)/test_proto
	$(OUT)/test_link

$(OUT)/test_proto: tests/test_proto.c proto/scq_proto.c proto/scq_proto.h tests/fixtures_a3955.h | $(OUT)
	$(CC) $(CFLAGS) $(SAN) -Iproto -Itests tests/test_proto.c proto/scq_proto.c -lm -o $@

$(OUT)/test_link: tests/test_link.c proto/scq_link.c proto/scq_proto.c $(wildcard proto/*.h) tests/fixtures_a3955.h | $(OUT)
	$(CC) $(CFLAGS) $(SAN) -Iproto -Itests tests/test_link.c proto/scq_link.c proto/scq_proto.c -lm -o $@

$(OUT):
	mkdir -p $@

# Regenerate the fixtures from an OpenSCQ30 checkout: make fixtures OPENSCQ30=/path/to/OpenSCQ30
fixtures:
	python3 tools/extract_fixtures.py $(OPENSCQ30)/lib/src/devices/soundcore/a3955.rs > tests/fixtures_a3955.h

clean:
	rm -rf $(OUT) .nanoapps/apps/openscq30/build
