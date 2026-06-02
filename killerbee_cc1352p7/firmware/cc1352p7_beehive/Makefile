NAME    ?= cc1352p7_beehive
SDK     ?= $(SIMPLELINK_SDK)
FRTOS   ?= $(FREERTOS_INSTALL_DIR)
DEV     := cc13x2x7_cc26x2x7
CC      = arm-none-eabi-gcc
LD      = arm-none-eabi-gcc
OBJCOPY = arm-none-eabi-objcopy
SIZE    = arm-none-eabi-size
ARCH_FLAGS = -mcpu=cortex-m4 -mfloat-abi=hard -mfpu=fpv4-sp-d16 -mthumb
CFLAGS = $(ARCH_FLAGS) \
  -std=gnu11 \
  -ffunction-sections -fdata-sections -fno-common -fomit-frame-pointer \
  -Os -g3 -Wall -Wno-unused-parameter -Wno-unused-but-set-variable \
  -DDeviceFamily_CC13X2X7 \
  -I$(SDK)/source \
  -I$(SDK)/source/ti/devices/$(DEV) \
  -I$(SDK)/source/ti/devices/$(DEV)/inc \
  -I$(SDK)/source/ti/devices/$(DEV)/driverlib \
  -I$(SDK)/source/ti/drivers \
  -I$(SDK)/source/ti/posix/gcc \
  -I$(SDK)/kernel/freertos \
  -I$(SDK)/kernel/freertos/dpl \
  -I$(FRTOS) -I$(FRTOS)/include -I$(FRTOS)/portable/GCC/ARM_CM4F \
  -Isrc \
  -I$(SDK)/kernel/freertos/builds/.meta/$(DEV)/release/pregenerated_configuration
LDFLAGS = $(ARCH_FLAGS) -Wl,--gc-sections -Wl,-Map=$(NAME).map \
  -T cc1352p7_gcc.lds --specs=nano.specs --specs=nosys.specs -nostartfiles
LIBS = \
  $(SDK)/source/ti/drivers/rf/lib/gcc/m4f/rf_multiMode_cc13x2.a \
  $(SDK)/source/ti/drivers/lib/gcc/m4f/drivers_cc13x2x7.a \
  $(SDK)/source/ti/grlib/lib/gcc/m4f/grlib.a \
  $(SDK)/source/ti/devices/$(DEV)/driverlib/bin/gcc/driverlib.lib
SYSLIBS = -lc -lm -lnosys -lgcc
APP_SRC = \
  src/main.c src/proto.c src/radio.c src/freertos_hooks.c \
  src/ti_radio_config.c src/ti_drivers_config.c src/ti_devices_config.c \
  src/startup_cc1352p7_gcc.c
FRTOS_SRC = \
  $(FRTOS)/tasks.c $(FRTOS)/queue.c $(FRTOS)/list.c $(FRTOS)/timers.c \
  $(FRTOS)/event_groups.c $(FRTOS)/stream_buffer.c \
  $(FRTOS)/portable/GCC/ARM_CM4F/port.c \
  $(FRTOS)/portable/MemMang/heap_4.c
DPL_DIR = $(SDK)/kernel/freertos/dpl
DPL_SRC = \
  $(DPL_DIR)/SemaphoreP_freertos.c \
  $(DPL_DIR)/ClockPCC26X2_freertos.c \
  $(DPL_DIR)/SystemP_freertos.c \
  $(DPL_DIR)/TimestampPCC26XX_freertos.c \
  $(DPL_DIR)/HwiPCC26X2_freertos.c \
  $(DPL_DIR)/EventP_freertos.c \
  $(DPL_DIR)/TimerPCC26XX_freertos.c \
  $(DPL_DIR)/MessageQueueP_freertos.c \
  $(DPL_DIR)/QueueP_freertos.c \
  $(DPL_DIR)/SwiP_freertos.c \
  $(DPL_DIR)/PowerCC26X2_freertos.c
APP_OBJ   = $(APP_SRC:.c=.o)
FRTOS_OBJ = $(patsubst $(FRTOS)/%.c,build/freertos/%.o,$(FRTOS_SRC))
DPL_OBJ   = $(patsubst $(DPL_DIR)/%.c,build/dpl/%.o,$(DPL_SRC))
OBJ       = $(APP_OBJ) $(FRTOS_OBJ) $(DPL_OBJ)
all: $(NAME).hex
$(NAME).out: $(OBJ) cc1352p7_gcc.lds
	@echo "  LD      $@"
	@$(LD) $(LDFLAGS) -o $@ -Wl,--start-group $(OBJ) $(LIBS) $(SYSLIBS) -Wl,--end-group
	@$(SIZE) $@
$(NAME).hex: $(NAME).out
	@echo "  HEX     $@"
	@$(OBJCOPY) -O ihex $< $@
src/%.o: src/%.c
	@echo "  CC      $<"
	@$(CC) $(CFLAGS) -c $< -o $@
build/freertos/%.o: $(FRTOS)/%.c
	@mkdir -p $(dir $@)
	@echo "  CC      $<"
	@$(CC) $(CFLAGS) -c $< -o $@
build/dpl/%.o: $(DPL_DIR)/%.c
	@mkdir -p $(dir $@)
	@echo "  CC      $<"
	@$(CC) $(CFLAGS) -c $< -o $@
BSL_TOOL ?= python3 /home/mike/ti/simplelink_cc13xx_cc26xx_sdk_8_32_00_07/source/third_party/cc2538-bsl/ti-python-sbl.py
BSL_PORT ?= /dev/ttyACM0

DSLITE  ?= /home/mike/ti/uniflash_9.5.0/dslite.sh
CCXML   ?= /home/mike/ti/uniflash_9.5.0/deskdb/content/TICloudAgent/linux/ccs_base/arm/cc1352p7_XDS110.ccxml

flash: $(NAME).hex
	$(DSLITE) --config=$(CCXML) --verbose --before Erase --run -f $(NAME).hex
flash-bsl: $(NAME).hex
	@echo ">>> Hold BTN-1 (S1), tap RESET (S2), release — board must already be in BSL mode"
	$(BSL_TOOL) -d CC13X2 -p $(BSL_PORT) -b 500000 -e -W $(NAME).hex -v
clean:
	rm -rf $(APP_OBJ) $(NAME).out $(NAME).hex $(NAME).bin $(NAME).map build/
.PHONY: all flash clean