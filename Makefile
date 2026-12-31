# 0xD74: build both firmware images from your own stock V1.11 segments (see README, "Build").
#
#   make            -> build/0xd74_dsp.bin (DATA_00E0, DSP) + build/0xd74_fw.bin (FIRMWARE, ARM)
#   make dsp | arm  -> one of them (CRASHLOG=1: crash-log build, see below)
#   make patch     -> build/0xd74.patch from those two images (what install.py uses; no Kenwood code inside). Not published:
#                     it holds the compiled codecs. build.py makes it too, in docker
#   make flash-dsp PORT=/dev/cu.usbmodemXXXX   (radio in programming mode: PTT + 1 at power-on)
#   make flash-arm PORT=/dev/cu.usbmodemXXXX
#
# These are the settings the release was tested with on the air. The DSP is always built clean
# (stale objects have produced boot loops).
PY        ?= .venv/bin/python
DSP_IMAGE ?= build/0xd74_dsp.bin
FW_IMAGE  ?= build/0xd74_fw.bin
PATCH     ?= build/0xd74.patch
LOGO      ?= --image boot_logo.png

# DV-mode 4FSK modulator gain/DC/high-pass per band, DMR wake-up/header/slot settings, test default target.
# TX_SWEEP: number of key-ups (since power-on) allowed to be digital; the stock default (8) is a test limit.
# Never add the calibration switches (TX_WAKE_SWEEP, TX_SHIFT_SWEEP, TX_DL_SWEEP, TX_B_SWEEP) here.
DSP_FLAGS := '-DTX_DV_K=1.68f,1.68f,1.68f,1.68f,1.68f,1.68f,1.68f,1.68f' '-DTX_DV_DC=0,0,0,0,0,0,0,0' \
             '-DTX_HPC_MS=0,0,0,0,0,0,0,0' '-DTX_WAKE=40' '-DTX_NHDR=10' '-DTX_DUP=1' '-DTX_SWEEP=100000' \
             '-DTX_FLCO=3' '-DTX_DST=9990u'
DSP_CALLP := --callp 1180bd8c=d74_txmod --callp 1180bd78=d74_txmod_dv

# CRASHLOG=1: crash-log build. The DSP keeps a record of its last events and the ARM's key-up trail in memory that
# survives a radio reset; about 20 s after the next boot the ARM appends it to /KENWOOD/TH-D74/0XD74/CRASH.LOG on
# the microSD (also over USB status packets: tools/dmr_pkt.py "crash rec", "arm trail"). Otherwise the release.
ifeq ($(CRASHLOG),1)
DSP_DBG   += -DDBG_CRASH
ARM_EXTRA += -DCRASH_TRAIL=1
DEBUG     := 1
endif
# DSPSNAP=1: diagnostic DSP image. If the DSP starts over by itself, its registers and memory from just before are kept
# (src/dsp/snap.asm; read with tools/dspsnap.py). The rest is the release's code.
ifeq ($(DSPSNAP),1)
DSP_DBG   += -DDSPSNAP
endif
# SMSLOG=1: diagnostic images (both) that note why an answer to one of our own DMR texts was missed (tools/smslog.py). With the
# development CAT commands, so that tools/smstest.py can send a series of texts. Never a release
ifeq ($(SMSLOG),1)
DSP_DBG   += -DDBG_SMS
ARM_EXTRA += -DSMS_LOG=1
endif
# FEC: the receivers' extra error correction (DMR and P25 link control repaired, YSF soft decisions; what it gains:
# src/test/rx_gain_test.c); on unless FEC=0. FECBENCH=1 (never a release): with the measurement of its cycles over USB
# (tools/dmr_pkt.py)
FEC ?= 1
ifeq ($(FECBENCH),1)
FEC       := 1
DSP_DBG   += -DDBG_FECBENCH
endif
ifeq ($(FEC),1)
DSP_FLAGS += '-DDMR_FEC=1' '-DP25_RS=1' '-DYSF_SOFT=1'
endif
# DEBUG=1 (and CRASHLOG=1): the ARM also gets the development CAT commands (screenshots with tools/thd74dbg.py, memory
# writes, keys, SD card; src/arm/catext.c) and the caller-ID diagnostics. The release has only ZV and ZR (read-only),
# which the codeplug editor and the installer use. Also a log of the last steps and a memory read that works while the UI
# hangs (tools/hangdump.py); if a task hangs, both go to CRASH.LOG by themselves (walk.c hang_check).
ARM_CAT := $(if $(filter 1,$(DEBUG) $(SMSLOG)),1,0)
ifeq ($(DEBUG),1)
ARM_EXTRA += -DCALLERID_DEBUG=1 -DHANG_LOG=1
endif

all: dsp arm

# TI_CGT: TI's C6000 code generation tools (v8.5.0.LTS), run in docker; or DSP_HOST=user@x86 host, or
# DSP_HOST=local where they are at /ti and src/ at /src, as in build.py's image (src/dsp/Makefile)
dsp:
	@test -n "$(TI_CGT)$(DSP_HOST)" || { echo "give TI_CGT=<c6000 code generation tools dir> or DSP_HOST=<user@x86 host> (see src/dsp/Makefile)"; exit 1; }
	$(MAKE) -C src/dsp clean
	$(MAKE) -C src/dsp image TI_CGT="$(TI_CGT)" DSP_HOST="$(DSP_HOST)" IMAGE=../../$(DSP_IMAGE) EXTRA="$(DSP_FLAGS) $(DSP_DBG)" \
	    L1P_WARN=$(if $(filter-out -DDBG_CRASH -DDSPSNAP -DDBG_SMS,$(DSP_DBG)),1,0) \
	    TXCALLP="$(DSP_CALLP)"
	$(PY) tools/thd74flash.py keycheck $(DSP_IMAGE)

arm:
	$(MAKE) -C src/arm -B catimage CAT_DEBUG=$(ARM_CAT) EXTRA="$(ARM_EXTRA)" LOGO="$(LOGO)" \
	    OUT=../../build/fw_base.bin CAT_OUT=../../$(FW_IMAGE)
	$(PY) tools/thd74flash.py keycheck $(FW_IMAGE)

flash-dsp:
	@test -n "$(PORT)" || { echo "give PORT=/dev/cu.usbmodemXXXX"; exit 1; }
	$(PY) tools/thd74flash.py flashseg --port $(PORT) --segment DATA_00E0 --image $(DSP_IMAGE) --execute

flash-arm:
	@test -n "$(PORT)" || { echo "give PORT=/dev/cu.usbmodemXXXX"; exit 1; }
	$(PY) tools/thd74flash.py flashstock --port $(PORT) --firmware $(FW_IMAGE) --execute

patch:
	$(PY) tools/od74patch.py make re/v111 $(FW_IMAGE) $(DSP_IMAGE) $(PATCH)

clean:
	$(MAKE) -C src/dsp clean
	$(MAKE) -C src/arm clean

.PHONY: all dsp arm flash-dsp flash-arm patch clean
