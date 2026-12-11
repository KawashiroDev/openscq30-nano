# OpenSCQ30 for iPod nano: the settings page. install.sh copies ../../proto/ to proto/ next to this
# file inside NanoApps' apps/openscq30/. Bluetooth comes from NanoApps 1.1.5+ (sdk/hb_bt.h).
APP_NAME   := openscq30
PROTO      := proto
SRCS       := scq_app.c $(PROTO)/scq_proto.c $(PROTO)/scq_link.c $(PROTO)/scq_device.c \
              $(PROTO)/scq_models.c $(PROTO)/scq_presets.c
LV_SURFACE := 1
EXTRA_CFLAGS += -I$(PROTO)
include ../../sdk/hb_app.mk
