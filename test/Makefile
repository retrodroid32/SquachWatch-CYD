# SquachWatch-CYD — host tests.
#
# The firmware's decoders are pure arithmetic over byte buffers with no
# radio behind them, which means they can be tested on a desktop against
# hand-built packets. That is worth doing precisely because the
# alternative is standing in a field with a drone: an endianness slip in
# a coordinate field produces a plausible-looking wrong answer, not a
# crash, and nothing on the device would ever tell you.
#
#   make          # build and run everything
#   make clean
#
# Include path mirrors sim/Makefile: the sim directory comes first so
# <Arduino.h> and friends resolve to its shims rather than to an ESP32
# core that is not installed on a build machine.

SRC  := ../src
INC  := ../include
SIM  := ../sim
OUT  := out

CXX      ?= g++
CXXFLAGS := -std=c++17 -O1 -g -Wall -Wextra -Wno-unused-parameter \
            -I$(SIM) -I$(INC)

# Any header edit can change an inline helper, enum, shim, or template used by
# a host test. The old rules listed only .cpp prerequisites, so make could run
# a stale binary after a header-only change. Rebuilding the small host suite is
# cheaper and safer than pretending those dependencies do not exist.
HOST_HEADERS := $(wildcard $(INC)/*.h) $(wildcard $(SIM)/*.h)

TESTS := category_roster_test hunt_history_test hunt_signal_test channel_yield_test remote_id_test rid_tracker_test ibeacon_test signatures_test emitter_roundtrip_test ignore_list_test hacker_test pwnagotchi_test shim_fidelity_test squachmesh_test qwerty_test meshmsg_test device_info_test security_test emote_script_test blackbox_test bingo_test hunt_test bgretire_test autoquiet_test framepush_test touchfit_test logindex_test dex_test regulars_test detection_labels_test detection_vectors_test detection_evidence_test alert_rules_test ignore_migrate_dev_test ignore_migrate_macs_test ignore_migrate_fail_test spam_test ble_adv_utils_test uifit_test mesh_airtime_test mesh_tx_policy_test mesh_appearance_test mesh_primary_transport_test mesh_visit_appearance_test watch_ack_test wifi_use_test wifi_use_policy_test wifi_use_policy_cyd32_test pet_throw_streak_test sd_timestamp_test sd_io_policy_test sd_pending_test sd_row_test gnss_test wigle_test

# Only the units under test get linked in. Pulling the whole firmware
# would drag in TFT_eSPI, NimBLE and the UI, and a test that needs a
# display driver to check a coordinate is not a test anybody runs.
remote_id_test_SRCS          := $(SRC)/remote_id.cpp
rid_tracker_test_SRCS        := $(SRC)/remote_id.cpp
ibeacon_test_SRCS            := $(SRC)/signatures.cpp
signatures_test_SRCS         := $(SRC)/signatures.cpp
detection_vectors_test_SRCS  := $(SRC)/signatures.cpp $(SRC)/remote_id.cpp
emitter_roundtrip_test_SRCS  := $(SRC)/remote_id.cpp
ignore_list_test_SRCS        := $(SRC)/ignore_list.cpp
watch_ack_test_SRCS         := $(SIM)/detection_sim.cpp $(SRC)/remote_id.cpp $(SRC)/ignore_list.cpp
hunt_signal_test_SRCS        := $(SIM)/detection_sim.cpp $(SRC)/remote_id.cpp $(SRC)/ignore_list.cpp
ignore_migrate_dev_test_SRCS := $(SRC)/ignore_list.cpp
ignore_migrate_macs_test_SRCS := $(SRC)/ignore_list.cpp
ignore_migrate_fail_test_SRCS := $(SRC)/ignore_list.cpp
hacker_test_SRCS             := $(SRC)/signatures.cpp
pwnagotchi_test_SRCS         := $(SRC)/signatures.cpp
squachmesh_test_SRCS         := $(SRC)/squachmesh.cpp
# The codec is #if SQUACH_MESH so it stays out of every shipping board.
# The test is the one place that wants it compiled regardless of build env.
squachmesh_test_FLAGS        := -DSQUACH_MESH=1
qwerty_test_SRCS             := $(SRC)/qwerty.cpp
qwerty_test_FLAGS            := -DSQUACH_MESH=1
# The protocol without the cipher -- see the top of meshmsg_test.cpp.
meshmsg_test_SRCS            := $(SRC)/meshmsg.cpp $(SRC)/meshwords.cpp
meshmsg_test_FLAGS           := -DSQUACH_MESH=1
# The emote scripts' tables and the setup byte's arithmetic.
emote_script_test_SRCS       := $(SRC)/emote_script.cpp
emote_script_test_FLAGS      := -DSQUACH_MESH=1
# The pages against the signature tables and the emulator's profiles.
device_info_test_SRCS        := $(SRC)/device_info.cpp $(SRC)/signatures.cpp
# The lock's arithmetic, through the sim's Preferences shim.
security_test_SRCS           := $(SRC)/security.cpp $(SRC)/ignore_list.cpp
# The rings, on the emulator's RAM flash. The two clock calls it makes are
# stubbed in the test.
blackbox_test_SRCS           := $(SRC)/blackbox.cpp
blackbox_test_FLAGS          := -DBLACKBOX_TEST
# One LOG row per device, over the same RAM flash.
logindex_test_SRCS           := $(SRC)/blackbox.cpp $(SRC)/log_index.cpp
# The DEX's cards and the record, through the Preferences shim; the clock is stubbed.
dex_test_SRCS                := $(SRC)/dex.cpp $(SIM)/detection_sim.cpp $(SRC)/remote_id.cpp $(SRC)/ignore_list.cpp
# The neighbours table; the clock is stubbed.
regulars_test_SRCS           := $(SRC)/regulars.cpp
# The card: winnable, and it keeps what it earned. The clock is stubbed in
# the test; the engine comes along for its lifetime counts.
bingo_test_SRCS              := $(SRC)/bingo.cpp $(SIM)/detection_sim.cpp $(SRC)/remote_id.cpp $(SRC)/ignore_list.cpp
bingo_test_FLAGS             := -DSQUACH_MESH=1
# An unfinished egg hunt, through the settings store. Theme and Clock are
# stubbed in the test; settings.cpp only calls a handful of each.
autoquiet_test_SRCS       := $(SIM)/detection_sim.cpp $(SRC)/remote_id.cpp $(SRC)/ignore_list.cpp
bgretire_test_SRCS := $(SRC)/settings.cpp
# Emulator stand-in exercises USE -> asynchronous result contract.
wifi_use_test_SRCS := $(SIM)/ota_sim.cpp
hunt_test_SRCS               := $(SRC)/settings.cpp
alert_rules_test_SRCS         := $(SRC)/settings.cpp
# Header-only, both: the colour arithmetic the overlapped frame push
# builds its table from is inline in frame_push.h, and the shim under
# test IS sim/TFT_eSPI.h.
framepush_test_SRCS          :=
shim_fidelity_test_SRCS      :=
# The touch mapping is plain arithmetic in touch_fit.h.
touchfit_test_SRCS           :=
# Header-only tracker flood arithmetic.
spam_test_SRCS               :=
ble_adv_utils_test_SRCS       :=
uifit_test_SRCS               :=
mesh_airtime_test_SRCS        :=
mesh_tx_policy_test_SRCS      :=
mesh_appearance_test_SRCS     := $(SRC)/squachmesh.cpp
mesh_appearance_test_FLAGS    := -DSQUACH_MESH=1
mesh_primary_transport_test_SRCS  := $(SRC)/meshmsg.cpp $(SRC)/meshwords.cpp $(SRC)/squachmesh.cpp
mesh_primary_transport_test_FLAGS := -DSQUACH_MESH=1
mesh_visit_appearance_test_SRCS :=
mesh_visit_appearance_test_FLAGS := -DSQUACH_MESH=1

# GNSS NMEA parser and WiGLE formatter host regression tests (groundwork only).
sd_row_test_SRCS            := $(SRC)/sd_row.cpp
gnss_test_SRCS              := $(SRC)/gnss.cpp $(SRC)/ubx.cpp
wigle_test_SRCS             := $(SRC)/wardrive_fmt.cpp $(SRC)/wifi_auth.cpp

.PHONY: all clean
all: $(addprefix run-,$(TESTS)) run-time-zone-test

$(OUT):
	@mkdir -p $(OUT)

define TEST_rule
$(OUT)/$(1): $(1).cpp $($(1)_SRCS) $(HOST_HEADERS) | $(OUT)
	@$$(CXX) $$(CXXFLAGS) $$($(1)_FLAGS) -o $$@ $$< $$($(1)_SRCS)

.PHONY: run-$(1)
run-$(1): $(OUT)/$(1)
	@./$(OUT)/$(1)
endef

$(foreach t,$(TESTS),$(eval $(call TEST_rule,$(t))))

clean:
	@rm -rf $(OUT)


# ---- the real SquachMesh cipher, opt-in -------------------------------------
# This target compiles src/meshcrypto.cpp against the host's mbedTLS 3 package.
# It is intentionally not part of plain `make`: CI runners do not install
# libmbedtls-dev, and silently skipping a missing crypto dependency would give a
# false green. On Debian/Ubuntu:
#   sudo apt-get install libmbedtls-dev
#   make -C test crypto
CRYPTO_SRCS := meshcrypto_test.cpp $(SRC)/meshcrypto.cpp $(SRC)/meshmsg.cpp $(SRC)/meshwords.cpp
CRYPTO_OBJS := $(addprefix $(OUT)/crypto/,$(notdir $(CRYPTO_SRCS:.cpp=.o)))

.PHONY: crypto
crypto: $(OUT)/meshcrypto_test
	@$(OUT)/meshcrypto_test

$(OUT)/crypto:
	@mkdir -p $(OUT)/crypto

$(OUT)/crypto/%.o: %.cpp $(HOST_HEADERS) | $(OUT)/crypto
	$(CXX) $(CXXFLAGS) -MMD -MP -DSQUACH_MESH=1 -c -o $@ $<

$(OUT)/crypto/%.o: $(SRC)/%.cpp $(HOST_HEADERS) | $(OUT)/crypto
	$(CXX) $(CXXFLAGS) -MMD -MP -DSQUACH_MESH=1 -c -o $@ $<

$(OUT)/meshcrypto_test: $(CRYPTO_OBJS)
	$(CXX) -o $@ $^ -lmbedcrypto

-include $(CRYPTO_OBJS:.o=.d)

# Validate the real firmware zone table/order without Arduino hardware.
.PHONY: run-time-zone-test
run-time-zone-test:
	@python3 time_zone_test.py
