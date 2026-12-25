# TH-D74 DSP patch (0xD74), built with TI's C6000 code generation tools only (build.sh, link.cmd, entry.asm).
#   make image TI_CGT=<c6000 code generation tools dir> IMAGE=... EXTRA=<-D flags> TXCALLP=<--callp ...>
#       -> $(IMAGE): stock DATA_00E0 + patch + the CALLP redirects
#   TI_CGT: TI's C6000 code generation tools (v8.5.0.LTS, build.sh checks it). Its tools are Linux binaries: they run in
#   docker (debian, linux/amd64).
#   make image EXTRA=-DDMR_STATUS=0   (no USB status packets)
# Flash: python3 ../../tools/thd74flash.py flashseg --segment DATA_00E0 --image $(IMAGE) --port /dev/cu.usbmodemXXXX --execute
ROOT    := ../..
PY      ?= $(ROOT)/.venv/bin/python
STOCK   ?= $(ROOT)/re/v111/02_DATA_00E0_00e00000.bin
IMAGE   ?= $(ROOT)/build/dsp_dmr.bin
EXTRA   ?=
# DMR TX: TXCALLP=--callp\ 1180bd8c=d74_txmod --callp\ 1180bd78=d74_txmod_dv (the top Makefile sets them)
TXCALLP ?=
ELF     := build/d74_hook.elf
# DSP_HOST=user@host: build on an x86-64 Linux host with docker instead (no amd64 emulation; ~10x faster than docker
# on an arm64 Mac). The code generation tools must be there in DSP_HOST_DIR/ti (copy TI_CGT there once); src/ is
# synced to DSP_HOST_DIR/src and build/ copied back.
DSP_HOST     ?=
DSP_HOST_DIR ?= 0xd74

.DEFAULT_GOAL := image
ifeq ($(DSP_HOST),)
$(ELF): FORCE
	@test -n "$(TI_CGT)" || { echo "give TI_CGT=<c6000 code generation tools dir>"; exit 1; }
	docker run --rm --platform linux/amd64 -v $(TI_CGT):/ti:ro -v $(abspath ..):/src -w /src/dsp \
	    debian:bookworm-slim sh /src/dsp/build.sh "$(EXTRA)" > build.log 2>&1 || { tail -30 build.log; exit 1; }
	@grep -E "warning|error" build.log || true
else ifeq ($(DSP_HOST),local)
$(ELF): FORCE
	sh /src/dsp/build.sh "$(EXTRA)" > build.log 2>&1 || { tail -30 build.log; exit 1; }
	@grep -E "warning|error" build.log || true
else
$(ELF): FORCE
	printf '%s' "$(EXTRA)" > build.extra
	rsync -az --delete --exclude test/ --exclude dsp/build/ --exclude dsp/build.log $(abspath ..)/ \
	    $(DSP_HOST):$(DSP_HOST_DIR)/src/
	ssh $(DSP_HOST) 'cd $(DSP_HOST_DIR) && docker run --rm -v $$PWD/ti:/ti:ro -v $$PWD/src:/src -w /src/dsp \
	    debian:bookworm-slim sh -c "sh /src/dsp/build.sh \"\$$(cat build.extra)\""' > build.log 2>&1; r=$$?; \
	    rm -rf build; rsync -az $(DSP_HOST):$(DSP_HOST_DIR)/src/dsp/build/ build/ || true; \
	    test $$r = 0 || { tail -30 build.log; exit 1; }
	@grep -E "warning|error" build.log || true
endif

image: $(ELF)
	@mkdir -p $(dir $(IMAGE))
	$(PY) $(ROOT)/tools/l1p_check.py build $(if $(filter 1,$(L1P_WARN)),|| echo "(L1P_WARN=1: measurement build, numbers above may be skewed)")
	$(PY) $(ROOT)/tools/dsp_patch.py $(STOCK) $(ELF) $(IMAGE) \
	    --callp 11804c54=d74_hook --callp 1180b790=d74_hook --callp 11814ec0=d74_txpack --callp 1180bb34=dstar_dec_a \
	    --callp 118115cc=hr_hdr_w --callp 11800498=hr_end_w --callp 11801880=hr_loss_w \
	    --callp 1180481c=af_gate_a --callp 11804858=af_gate_b $(TXCALLP) $(if $(findstring DSPSNAP,$(EXTRA)),--entry d74_snap)

clean:
	rm -rf build build.log build.extra
FORCE:
.PHONY: image clean FORCE
