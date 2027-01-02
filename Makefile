# export RETRO68=/path/to/Retro68-build/toolchain
RETRO68 ?= $(HOME)/hackplace/macfoo/Retro68-build/toolchain
CC=$(RETRO68)/bin/m68k-apple-macos-gcc
REZ=$(RETRO68)/bin/Rez
CFLAGS=-O2 -Wall -Wno-multichar -Wno-array-bounds
LDFLAGS=-lRetroConsole
RINCLUDES=$(RETRO68)/m68k-apple-macos/RIncludes
REZFLAGS=-I$(RINCLUDES)

all: BusTiming.bin LC475Check.bin IWMCheck.bin IWMCheck2.bin IWMCheck3.bin MOOFWrite.bin IWMEdge.bin BusTiming-1.4MB.img

BusTiming.bin: BusTiming.code.bin
	$(REZ) $(REZFLAGS) \
		--copy "BusTiming.code.bin" \
		"$(RINCLUDES)/Retro68APPL.r" \
		-t "APPL" -c "????" \
		-o BusTiming.bin --cc "._BusTiming.ad" --cc BusTiming.dsk
	python3 macbin2.py BusTiming.bin

# 1.44 MB HFS floppy image, for Macs whose drive can't read 800K disks any more
BusTiming-1.4MB.img: BusTiming.bin LC475Check.bin
	rm -f $@
	dd if=/dev/zero of=$@ bs=1024 count=1440 status=none
	hformat -l BusTiming $@ >/dev/null
	hcopy -m BusTiming.bin :
	hcopy -m LC475Check.bin :
	humount >/dev/null

BusTiming.code.bin: bustiming.o bt_call.o se_sections.o st_call.o
	$(RETRO68)/bin/m68k-apple-macos-g++ $^ -o $@ $(LDFLAGS)

bustiming.o: bustiming.c
	$(CC) $(CFLAGS) -c $< -o $@

bt_call.o: bt_call.s
	$(CC) -c $< -o $@

se_sections.o: se_sections.c
	$(CC) $(CFLAGS) -c $< -o $@

st_call.o: st_call.s
	$(CC) -c $< -o $@

LC475Check.bin: LC475Check.code.bin
	$(REZ) $(REZFLAGS) \
		--copy "LC475Check.code.bin" \
		"$(RINCLUDES)/Retro68APPL.r" \
		-t "APPL" -c "????" \
		-o LC475Check.bin --cc "._LC475Check.ad" --cc LC475Check.dsk

LC475Check.code.bin: lc475check.o
	$(RETRO68)/bin/m68k-apple-macos-g++ $^ -o $@ $(LDFLAGS)

lc475check.o: lc475check.c
	$(CC) $(CFLAGS) -c $< -o $@

IWMCheck.bin: IWMCheck.code.bin
	$(REZ) $(REZFLAGS) \
		--copy "IWMCheck.code.bin" \
		"$(RINCLUDES)/Retro68APPL.r" \
		-t "APPL" -c "????" \
		-o IWMCheck.bin --cc "._IWMCheck.ad" --cc IWMCheck.dsk

IWMCheck.code.bin: iwmcheck.o iwm_call.o
	$(RETRO68)/bin/m68k-apple-macos-g++ $^ -o $@ $(LDFLAGS)

iwmcheck.o: iwmcheck.c
	$(CC) $(CFLAGS) -c $< -o $@

iwm_call.o: iwm_call.s
	$(CC) -c $< -o $@

IWMCheck2.bin: IWMCheck2.code.bin
	$(REZ) $(REZFLAGS) \
		--copy "IWMCheck2.code.bin" \
		"$(RINCLUDES)/Retro68APPL.r" \
		-t "APPL" -c "????" \
		-o IWMCheck2.bin --cc "._IWMCheck2.ad" --cc IWMCheck2.dsk

IWMCheck2.code.bin: iwmcheck2.o iwm_call.o
	$(RETRO68)/bin/m68k-apple-macos-g++ $^ -o $@ $(LDFLAGS)

iwmcheck2.o: iwmcheck2.c
	$(CC) $(CFLAGS) -c $< -o $@

IWMCheck3.bin: IWMCheck3.code.bin
	$(REZ) $(REZFLAGS) \
		--copy "IWMCheck3.code.bin" \
		"$(RINCLUDES)/Retro68APPL.r" \
		-t "APPL" -c "????" \
		-o IWMCheck3.bin --cc "._IWMCheck3.ad" --cc IWMCheck3.dsk
	python3 macbin2.py IWMCheck3.bin

# A Toolbox application: no console library
IWMCheck3.code.bin: iwmcheck3.o iwm3_call.o
	$(RETRO68)/bin/m68k-apple-macos-g++ $^ -o $@

# No C library: keep GCC from turning loops into memset calls
iwmcheck3.o: iwmcheck3.c
	$(CC) $(CFLAGS) -fno-tree-loop-distribute-patterns -c $< -o $@

iwm3_call.o: iwm3_call.s
	$(CC) -c $< -o $@

MOOFWrite.bin: MOOFWrite.code.bin moofwrite.r
	$(REZ) $(REZFLAGS) \
		--copy "MOOFWrite.code.bin" \
		moofwrite.r "$(RINCLUDES)/Retro68APPL.r" \
		-t "APPL" -c "????" \
		-o MOOFWrite.bin --cc "._MOOFWrite.ad" --cc MOOFWrite.dsk
	python3 macbin2.py MOOFWrite.bin

MOOFWrite.code.bin: moofwrite.o mw_call.o
	$(RETRO68)/bin/m68k-apple-macos-g++ $^ -o $@

moofwrite.o: moofwrite.c
	$(CC) $(CFLAGS) -fno-tree-loop-distribute-patterns -c $< -o $@

mw_call.o: mw_call.s
	$(CC) -c $< -o $@

IWMEdge.bin: IWMEdge.code.bin iwmedge.r
	$(REZ) $(REZFLAGS) \
		--copy "IWMEdge.code.bin" \
		iwmedge.r "$(RINCLUDES)/Retro68APPL.r" \
		-t "APPL" -c "????" \
		-o IWMEdge.bin --cc "._IWMEdge.ad" --cc IWMEdge.dsk
	python3 macbin2.py IWMEdge.bin

IWMEdge.code.bin: iwmedge.o ie_call.o
	$(RETRO68)/bin/m68k-apple-macos-g++ $^ -o $@

iwmedge.o: iwmedge.c
	$(CC) $(CFLAGS) -fno-tree-loop-distribute-patterns -c $< -o $@

ie_call.o: ie_call.s
	$(CC) -c $< -o $@

.PHONY: clean
clean:
	rm -f IWMCheck.bin IWMCheck.code.bin IWMCheck.code.bin.gdb IWMCheck.ad ._IWMCheck.ad IWMCheck.dsk IWMCheck2.bin IWMCheck2.code.bin IWMCheck2.code.bin.gdb IWMCheck2.ad ._IWMCheck2.ad IWMCheck2.dsk IWMCheck3.bin IWMCheck3.code.bin IWMCheck3.code.bin.gdb IWMCheck3.ad ._IWMCheck3.ad IWMCheck3.dsk MOOFWrite.bin MOOFWrite.code.bin MOOFWrite.code.bin.gdb MOOFWrite.ad ._MOOFWrite.ad MOOFWrite.dsk IWMEdge.bin IWMEdge.code.bin IWMEdge.code.bin.gdb IWMEdge.ad ._IWMEdge.ad IWMEdge.dsk LC475Check.bin LC475Check.code.bin LC475Check.code.bin.gdb LC475Check.ad ._LC475Check.ad LC475Check.dsk BusTiming-1.4MB.img BusTiming.bin BusTiming.code.bin BusTiming.code.bin.gdb *.o BusTiming.ad ._BusTiming.ad BusTiming.dsk
