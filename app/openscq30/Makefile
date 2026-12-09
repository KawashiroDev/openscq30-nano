# OpenSCQ30 for iPod nano: the settings page. install.sh copies ../../proto/ to proto/ next to this
# file inside NanoApps' apps/openscq30/. Bluetooth comes from the resident (sdk/hb_bt.h).
APP_NAME   := openscq30
PROTO      := proto
SRCS       := scq_app.c $(PROTO)/scq_proto.c $(PROTO)/scq_link.c
LV_SURFACE := 1
EXTRA_CFLAGS += -I$(PROTO)
include ../../sdk/hb_app.mk
