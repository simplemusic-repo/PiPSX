# The emulator core as one object file: PCSX-ReARMed, its C library and core/*.c.
# Called by scripts/build-kernel.sh in the build folder (ROOT, PCSX, PREFIX, CPU).
OWN	= fine fine_gte glue threads psx menu font8x16 menufont hdmi
OBJS	= $(OWN:%=own_%.o)
ENTRY	= psx_doing psx_main psx_speed psx_fps psx_corners psx_longest psx_pauses psx_rate px_in_use px_folder_mounts px_font \
	  menu_key menu_is_open menu_draw menu_dirty menu_pads menu_mouse menu_say options options_load options_save options_defaults hdmi_lines hdmi_lowest \
	  px_lines px_faces pad_set pad_set_right pad_set_name pad_there
CPUFLAGS = -mcpu=$(CPU) $(CPUEXTRA) -mno-outline-atomics -fno-common -fno-stack-protector
INCLUDE	= -I$(ROOT)/core/include -include px_compat.h
FLAGS	= -O2 $(CPUFLAGS) -ffunction-sections -fdata-sections -fno-strict-aliasing -D_GNU_SOURCE $(INCLUDE) \
	  -I$(ROOT)/core -I$(PCSX) -I$(PCSX)/include -I$(PCSX)/deps/libretro-common/include -MMD -MP

core.o: $(OBJS) pcsx.stamp $(ROOT)/core/Makefile
	$(PREFIX)g++ -nostartfiles -nodefaultlibs -r -o core-all.o $(OBJS) pcsx.a -Wl,--gc-sections $(ENTRY:%=-Wl,-u,%) \
		-Wl,--start-group -lc -lm -lgcc -Wl,--end-group
	$(PREFIX)objcopy $(ENTRY:%=--keep-global-symbol=%) core-all.o $@

# its own Makefile finds out by itself what has changed
.PHONY: pcsx
pcsx.stamp: pcsx
	@cmp -s pcsx.a pcsx.last || { cp pcsx.a pcsx.last; touch $@; }
pcsx:
	+CFLAGS="-O2 $(CPUFLAGS) -D_GNU_SOURCE $(INCLUDE) -I$(ROOT)/core" $(MAKE) -s -C $(PCSX) -f Makefile.libretro platform=pipsx TARGET=$(CURDIR)/pcsx.a OBJDIR=$(CURDIR)/pcsx \
		CC=$(PREFIX)gcc CXX=$(PREFIX)g++ AS=$(PREFIX)as LD=$(PREFIX)ld AR=$(PREFIX)ar NO_UNDEF_CHECK=1 > pcsx.log

own_%.o: $(ROOT)/core/%.c $(ROOT)/VERSION
	$(PREFIX)gcc -std=gnu11 -Wall $(FLAGS) -DPX_VERSION=\"$(VERSION)\" $(MODELDEF) -c $< -o $@
%.d: ;
-include $(OBJS:.o=.d)
