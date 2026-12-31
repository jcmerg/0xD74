CC = arm-none-eabi-gcc
CFLAGS = -mcpu=arm926ej-s -mthumb -mthumb-interwork -Os -ffreestanding -fno-builtin -nostdlib -Wall $(EXTRA)
STOCK_FW ?= ../../re/v111/00_FIRMWARE_00200000.bin
# base image: the stock V1.11 FIRMWARE segment
BASE_FW ?= $(STOCK_FW)
OUT ?= ../../build/fw_callerid.bin
# firmware version (version.c and the header's version field, VER_PATCHES): up to 9 characters
VERSION ?= V2.17
VERSION_HEX := $(shell printf '%-15.15s' '$(VERSION)' | od -An -tx1 | tr -d ' \n')

# power-on logo: full screen 240x180 (logo.c + tools/boot_logo.py --full). LOGO is boot_logo.py's source
# option: default boot_logo.png (0xD74, 480x360 -> 240x180); LOGO="--image /path/logo.png" (240x180) or
# LOGO="--text N0CALL" to override; LOGO= keeps the stock KENWOOD logo
LOGO ?= --image boot_logo.png
LOGO_BIN ?= ../../build/logo_full.raw
PYV  ?= ../../.venv/bin/python
LOGO_OBJ   = $(if $(strip $(LOGO)),logo.o)
LOGO_PATCH = $(if $(strip $(LOGO)),--bl c006270e=boot_logo:c00a8c14)

callerid.elf: callerid.c ui.c menu.c sdlook.c version.c trim.c walk.c dualdv.c mmdvm.c digi.c modeicon.c pager_tx.c dapnet.c pgst.c pghot.c pos.c pos.h dmr_data.c dmr_sms.c dmr_sms.h logo.c link.ld $(BASE_FW)
	$(if $(strip $(LOGO)),$(PYV) ../../tools/boot_logo.py --full $(LOGO_BIN) $(LOGO))
	$(if $(strip $(LOGO)),$(CC) $(CFLAGS) '-DLOGO_BIN="$(LOGO_BIN)"' -c logo.c -o logo.o)
	$(CC) $(CFLAGS) -c callerid.c -o callerid.o
	$(CC) $(CFLAGS) -c ui.c -o ui.o
	$(CC) $(CFLAGS) '-DMENU_SRC="$(BASE_FW)"' -c menu.c -o menu.o
	$(CC) $(CFLAGS) -c sdlook.c -o sdlook.o
	$(CC) $(CFLAGS) '-DD74_VERSION="$(VERSION)"' -c version.c -o version.o
	$(CC) $(CFLAGS) '-DMENU_SRC="$(BASE_FW)"' -c trim.c -o trim.o
	$(CC) $(CFLAGS) -c walk.c -o walk.o
	$(CC) $(CFLAGS) -c dualdv.c -o dualdv.o
	$(CC) $(CFLAGS) -c mmdvm.c -o mmdvm.o
	$(CC) $(CFLAGS) -c digi.c -o digi.o
	$(CC) $(CFLAGS) -c modeicon.c -o modeicon.o
	$(CC) $(CFLAGS) -c pager_tx.c -o pager_tx.o
	$(CC) $(CFLAGS) -c dapnet.c -o dapnet.o
	$(CC) $(CFLAGS) -c pgst.c -o pgst.o
	$(CC) $(CFLAGS) -c pghot.c -o pghot.o
	$(CC) $(CFLAGS) -c pos.c -o pos.o
	$(CC) $(CFLAGS) -c dmr_data.c -o dmr_data.o
	$(CC) $(CFLAGS) -c dmr_sms.c -o dmr_sms.o
	$(CC) -mcpu=arm926ej-s -mthumb -nostdlib -T link.ld -Wl,--no-warn-rwx-segments -o $@ callerid.o ui.o menu.o sdlook.o version.o trim.o walk.o dualdv.o mmdvm.o digi.o modeicon.o pager_tx.o dapnet.o pgst.o pghot.o pos.o dmr_data.o dmr_sms.o $(LOGO_OBJ) -lgcc

# handler-table entry 92 (DSP-message handler) 0xc00c2cc9 -> dmr_dsp_handler
# main-screen layout (ui.c):
#  0xC013DB98 / 0xC013DBB8: INACTIVE region table, layout 1 (empty in stock) -> single-band strip regions
#  0xC013D384 / 3AC / 564 / 58C: ACTIVE A L4, A L5, B L4, B L5 idx 4 (empty) -> dual-mode call line
#  0xC002EDBC/C8/D4/E0: UI inactive-kind redraw entries 0xA..0xD (single-band panes) -> single_strip
#  0xC002ED50 + 12*(k-1), k = 1..9: inactive-kind redraw entries (dual mode) -> dual_inactive
#  0xC0141418: UI command 0x11 ([BCN] key), 5th check -> bcn_key (pager_tx.c): the position over DMR
#  0xC0162F98: DV/DR module vtable +0x20, battery-saver band status -> dv_saver
UI_PATCHES = --word c013db98=strip_a:00000000 --word c013dbb8=strip_b:00000000 \
	--word c013d384=dv_call_a4:00000000 --word c013d3ac=dv_call_a5:00000000 \
	--word c013d564=dv_call_b4:00000000 --word c013d58c=dv_call_b5:00000000 \
	--ptr c002edbc=single_strip:c002ef3b --ptr c002edc8=single_strip:c002ef75 \
	--ptr c002edd4=single_strip:c002ef97 --ptr c002ede0=single_strip:c002efb9 \
	$(foreach a,c002ed50 c002ed5c c002ed68 c002ed74 c002ed80 c002ed8c c002ed98 c002eda4 c002edb0,--ptr $(a)=dual_inactive:c0053aa9) \
	--ptr c0162f98=dv_saver:c00f23e9 --ptr c0141418=bcn_key:c0033839
# DMR ID / NXDN ID menu items (menu.c): Configuration > System > 993 / 994 / 995 (DMR ID, NXDN ID, Pager RIC), new items 201..203
#  item table 0xC012F138 relocated: 6 literals + 2 adr->ldr (+ the old table's first word as their literal),
#  count bounds 201->202 / wrap 200->201, System subgroup 3->4 items; text-editor map via a literal;
#  label getter 0xC0000238 hooked (ldr r3,[pc,#0]; bx r3; .word t0_label). Item 206 = 998 "P25 NAC" (bounds 207 / wrap
#  206, System 9 items). Text-editor descriptors 0xC0060240 relocated to ed_desc (menu.c, slots 41..43 + 47): 9 literals,
#  and the adr at 0xC0060208 becomes ldr from the old table's first word, which then holds ed_desc
MENU_PATCHES = $(foreach a,c003ed58 c005f150 c0069a7c c0088034 c012ea2c c012ef2c,--word $(a)=menu_items:c012f138) \
	--half c012f0f0=4911:a111 --half c012f118=4807:a007 --word c012f138=menu_items:00050036 \
	--half c012f106=2ded:2dc9 --half c012ed3c=2ded:2dc9 --half c012ed42=22ec:22c8 --half c0150430=000a:0003 \
	--half c005e5f8=4b06:a306 --word c005e614=str_map:00010099 \
	$(foreach a,c005e850 c005eb7c c005ee5c c005f144 c005f3b8 c005f5c4 c005f8fc c005fbc0 c005ff54,--word $(a)=ed_desc:c0060240) \
	--half c0060208=480d:a00d --word c0060240=ed_desc:007f7f00 \
	--half c0000238=4b00:b538 --half c000023a=4718:0004 --ptr c000023c=t0_label:f00f000d \
	--bl c005eba2=ed_key:c005f5c8 \
	--bl c012ee5e=menu_num:c00304ec --bl c012e6e4=menu_digit:c012ea98 --bl c012e742=menu_digit:c012ea98 \
	--bl c013b0e2=menu_voice:c010febe \
	--half c012f0b0=000a:0009 --word c012f0b4=aprs_subs:c015033c \
	--half c012f0bc=0008:0005 --word c012f0c0=dig_subs:c0150384 \
	--half c01301fa=4b01:b538 --half c01301fc=4718:f6ec --half c01301fe=46c0:fd4e --ptr c0130200=menu_group:88032100
#  Item 217 = 650 "Voice AGC" in a 6th Digital submenu "Digital Modes" (dig_subs; bounds 218 / wrap 217); item 218 =
#  651 "DMR RX" (TG Filter / Monitor), item 219 = 652 "DMR OVCM" (Off / On), item 220 = 653 "YSF TX" (DN / VW), item 221 = 654
#  "Position TX" (Off / Manual / On / 1 .. 60 min), item 222 = 655 "DMR APRS ID" (text editor 51); a 7th submenu 66x "Pager": items 223..226 = 660 "Pager TX Rate", 661 "Pager TX Call", 662 "Pager RX", 663 "Pager Clock"; an 8th, 67x "Rubrics":
#  items 227..236 = 670..679 "Rubric 1..10" (bounds 237 / wrap 236).
#  Item 207 = "DMR Color Code" (bounds 208 / wrap 207, System full at 10 items), numbered 992: number drawing, digit
#  keys 2 / 9 and voice guide go through menu_num / menu_digit / menu_voice
# SD DMR-ID lookup (sdlook.c): Fs task main loop's dispatcher call -> fs_hook (handles 0x01208001, else stock)
SD_PATCHES = --bl c01644b8=fs_hook:c007fef0
# digital TX frequency trim (trim.c): TX-on frequency call, list editor 130 for menu item 204 (996)
#  bl @ 0xC00C561E (TX on: c00632c4(hz, band)) -> tx_freq; item->editor lookup c003dea0 and T1 option text c0003d54
#  replaced (ldr r3,[pc,#0]; bx r3; .word fn); list-editor descriptor table 0xC003ED5C relocated (5 literals)
TRIM_PATCHES = --bl c00c561e=tx_freq:c00632c4 --bl c00c582c=tx_off:c00c5898 \
	--half c003dea0=4b00:b430 --half c003dea2=4718:0001 --ptr c003dea4=le_lookup:00102200 \
	--half c0003d54=4b00:b538 --half c0003d56=4718:0004 --ptr c0003d58=t1_text:f00b000d \
	$(foreach a,c003e180 c003e354 c003e808 c003e86c c003ed50,--word $(a)=le_desc:c003ed5c) \
	--half c003eb28=4b8c:a38c --half c003ecec=481b:a01b --word c003ed5c=le_desc:5f000700
#  (two functions address the table with adr: they become ldr from the old table's first word, which now holds le_desc)
# band mode icons (modeicon.c): the 4 display-task calls of the icon draw 0xc00764c4
ICON_PATCHES = $(foreach a,c0072dfe c0073002 c007307a c00756f6,--bl $(a)=mode_icon_draw:c00764c4)
# MMDVM modem (mmdvm.c): the Com router's owner-1 (CAT) consumer call c008f3be -> mmdvm_com, which splits MMDVM
# frames (E0 len cmd ...) out of each received chunk and passes the CAT bytes on to c00c25e2
# terminal-mode TX with the transmitter off (mmdvm.c): TX prepare (handler 17), the state-8/9
# step dispatcher calls and the PA-on call go through mmdvm.c; with mmdvm_term off they call the stock functions
MMDVM_PATCHES = --bl c008f3be=mmdvm_com:c00c25e2 \
	--bl c00c3406=term_tx_prep:c00c55de --bl c00c399c=term_tx_step:c00c56c8 --bl c00c39d8=term_tx_step:c00c56c8 \
	--bl c00c5702=term_pa_on:c00632cc \
	--bl c00f0aa6=hs_txcfg:c00ecd30 --bl c00f0aaa=hs_txhdr:c00ecfe8
# Com task (id 11) stack: task table 0xC01512BC, stride 0x1C: size 0x200 -> 0x800, base -> com_stack (mmdvm.c); and the
# base in the Sys task's stack-overflow check (table 0xC0095098 {base, fill word} x 25): a mismatch there is fatal
STACK_PATCHES = --half c01513e0=0800:0200 --word c01513e4=com_stack:c235573c --word c00950e8=com_stack:c235573c
# version shown on the radio (version.c): version getter c006a72c -> ldr r3,[pc,#0]; bx r3; .word fw_version
VER_PATCHES = --half c006a72c=4b00:b57f --half c006a72e=4718:0006 --ptr c006a730=fw_version:24092500 \
	--bytes c00000a0=$(VERSION_HEX):56312e31312e303030202020202020 \
	--bl c002b0d2=stock_version:c0027a50 --bl c00b6200=stock_version:c0027a50
# (header version field "V1.11.000" -> $(VERSION), space padded: bootloader "Current Version" + update-protocol compare;
#  CAT FV and c00b6200 keep reading "V1.11.000" through stock_version)
# dual D-STAR receive: the stock DSP already runs a D-STAR receiver and an
# AMBE decoder per band and mixes both; only these UI-task checks keep the second band out of DV/DR. DV is allowed
# on both bands; DR only while the other band is not DR (the D74 has a single DR route state).
#  [MODE] key c008d838: "other band DV/DR" check -> never (cmp #255); DV->DR toggle c008d872 -> mode_dvdr (DV while
#   the other band is DR)
#  mode set c0011950: band A / B DV -> ok; DR refused only against DR
#  channel recall/scan c001ed7a: same per band;  [MR] c0011da6, CAT MD/FO c00153ca/c0015410: no cross-band check
#  priority scan c0011cee: drop the band-B refusal (band A's stays)
#  display: c0037e6c resets the radio (fatal 0x600003) when c0039584 finds the (layout A, layout B) pair in the
#  blacklist at 0xC013DBF4 = every DV/DR pair (4..7, 4..7); terminate the list at its first entry
#  UI: "DV band" getter c001a0a4 -> dv_band (dualdv.c); D-STAR RX event slots -> rxw_* (event band for dv_band)
#  kept stock for now: the power-on fix-up c0011c7e (both DV/DR at boot -> band B back to FM), a safety net
DUAL_PATCHES = --half c008d83a=fb6e:fa12 --half c008d83c=28ff:2801 --bl c008d872=mode_dvdr:c0011e32 \
	--half c001195e=d015:d00b --half c0011980=46c0:d01c --half c0011992=d010:d006 --half c00119aa=46c0:d007 \
	--half c001edb8=d010:d006 --half c001edd0=46c0:d017 --half c001ede2=d00b:d001 --half c001edf0=46c0:d007 \
	--half c0011da6=e00c:d10c --half c00153ca=e047:d147 --half c0015410=e008:2e00 \
	--half c0011cee=e010:2000 --half c013dbf4=ffff:0004 \
	--half c001a0a4=4b00:b5f8 --half c001a0a6=4718:2400 --ptr c001a0a8=dv_band:fed0f7f6 \
	--ptr c0160154=rxw_ed00:c004410d --ptr c016015c=rxw_ed01:c0044115 --ptr c0160164=rxw_ed0d:c004411d \
	--ptr c016016c=rxw_ed03:c0044125 --ptr c0160174=rxw_ed04:c004412d --ptr c016017c=rxw_ed02:c0044135 \
	--ptr c0160184=rxw_ed05:c004413d --ptr c016018c=rxw_ed07:c0044145
# APRS digipeater (digi.c), menus 590..598 (items 208..216 above):
#  Rp: received raw frame c010b518 -> digi_rx_hook; APRS-mode beacon build on a TNC PTT request c010ce44 -> digi_arm
#  App: 0xEE0202 frame c003a1f0, 0xEE0702 DCD c003a1d0, hold-off timer end c003a412 -> digi_app_rx/_stat/digi_holdoff
#  pop-up top line: its callsign copy (memcpy) c0050b3e -> popup_call (ui.c: a message pop-up's sender, e.g. a page)
#  POCSAG TX (pager_tx.c): sent-message record builder c007de88 -> pg_msg_new, list re-send
#  c007d3d6 -> pg_msg_resend (a message to PG<RIC> becomes a page)
#  large call pop-up: repeater lines c0050506 -> call_rpt_lines, message line c005074e -> call_msg_line (ui.c)
# stock QSO log, received FM signals: not on a pager channel (ui.c)
QSO_PATCHES = --bl c00445f8=qso_log_rx:c0045288 --bl c004469c=qso_log_rx:c0045288
DIGI_PATCHES = --bl c0050b3e=popup_call:c00105de --bl c005089a=popup_moved:c005b36e --bl c0051428=popup_ptt:c0050970 --bl c005002a=call_rpt_lines:c0050506 --bl c005007e=call_msg_line:c005074e --bl c007d2f2=pg_msg_new:c007de88 --bl c003a094=pg_msg_resend:c007d3d6 --bl c010b4b0=digi_rx_hook:c010b518 --bl c010b416=digi_arm:c010ce44 \
	--bl c004416e=digi_app_rx:c003a1f0 --bl c0044166=digi_app_stat:c003a1d0 --bl c014d1e8=digi_holdoff:c003a412 \
	--bl c00a043c=ui_loop_tick:c006464a --bl c00a04b0=ui_app_msg:c0023a60
image: callerid.elf
	python3 ../../tools/arm_patch.py $(BASE_FW) callerid.elf $(OUT) --ptr c011a058=dmr_dsp_handler:c00c2cc9 $(UI_PATCHES) $(MENU_PATCHES) $(SD_PATCHES) $(VER_PATCHES) $(TRIM_PATCHES) $(ICON_PATCHES) $(DUAL_PATCHES) $(QSO_PATCHES) $(MMDVM_PATCHES) $(STACK_PATCHES) $(DIGI_PATCHES) $(LOGO_PATCH)

clean:
	rm -f callerid.o ui.o menu.o sdlook.o version.o trim.o walk.o dualdv.o mmdvm.o digi.o modeicon.o pager_tx.o dapnet.o pgst.o pghot.o pos.o dmr_data.o dmr_sms.o logo.o callerid.elf \
	    catext.o catext.elf
.PHONY: image clean

# ---- 0xD74 CAT commands (catext.c), installed on top of the caller-ID image: ZV ZR always (editor, installer);
# with CAT_DEBUG=1 also the development commands (ZW ZS ZT ZK ZE ZD and the SD card ones).
# relocated CAT table: dispatchers D1 (0xc002a6cc) / D2 (0xc002a798) load its address from the old table's first
# word (adr -> ldr literal, same offset) and compare against CAT_N (53 stock + ours)
CAT_DEBUG ?= 0
CAT_N_HEX = $(if $(filter 1,$(CAT_DEBUG)),46,37)
CAT_OUT ?= ../../build/fw_cat.bin
catext.elf: catext.c cat_stock.h catext.ld callerid.elf
	$(CC) $(CFLAGS) -DCAT_DEBUG=$(CAT_DEBUG) -c catext.c -o catext.o
	$(CC) -mcpu=arm926ej-s -mthumb -nostdlib -T catext.ld -Wl,--no-warn-rwx-segments -Wl,--just-symbols=callerid.elf -o $@ catext.o -lgcc

catimage: image catext.elf
	python3 ../../tools/arm_patch.py $(OUT) catext.elf $(CAT_OUT) \
	    --half c002a71a=2d$(CAT_N_HEX):2d35 --half c002a720=4842:a042 \
	    --half c002a7d6=2c$(CAT_N_HEX):2c35 --half c002a7dc=4813:a013 \
	    --word c002a82c=cat_table:c00650d9
.PHONY: catimage

