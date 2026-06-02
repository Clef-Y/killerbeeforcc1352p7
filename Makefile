#
# Makefile for cc1352p7_beehive firmware.
#
# This is a thin wrapper around the SimpleLink Low-Power F2 SDK build
# infrastructure. Two ways to build:
#
#   1) Code Composer Studio: import as a project, set Target = LP-CC1352P7-1,
#      RTOS = FreeRTOS, then Build. The .syscfg file alongside this Makefile
#      configures the GPIO + UART2 pinmux for the XDS110 application UART.
#
#   2) gmake from CLI (Linux):
#        export SIMPLELINK_SDK=/opt/ti/simplelink_cc13xx_cc26xx_sdk_7_41_00_17
#        export FREERTOS=/opt/ti/FreeRTOSv202112.00
#        export TI_ARMCGT=/opt/ti/ccs1240/tools/compiler/ti-cgt-armllvm_3.2.2.LTS
#        make
#
NAME        ?= cc1352p7_beehive

SIMPLELINK_SDK ?= /opt/ti/simplelink_cc13xx_cc26xx_sdk
FREERTOS       ?= /opt/ti/FreeRTOSv202112.00
TI_ARMCGT      ?= /opt/ti/ccs/tools/compiler/ti-cgt-armllvm

CC      = $(TI_ARMCGT)/bin/tiarmclang
AR      = $(TI_ARMCGT)/bin/tiarmar
LD      = $(TI_ARMCGT)/bin/tiarmclang
HEX     = $(TI_ARMCGT)/bin/tiarmobjcopy

DEVICE  = cc1352p7
DEVICE_FAMILY = DeviceFamily_CC13X2X7

CFLAGS = \
    -mcpu=cortex-m4 -mfloat-abi=hard -mfpu=fpv4-sp-d16 -mthumb \
    -O2 -g -Wall -Wno-unused-but-set-variable \
    -D$(DEVICE_FAMILY) \
    -I$(SIMPLELINK_SDK)/source \
    -I$(SIMPLELINK_SDK)/source/ti/devices/$(DEVICE) \
    -I$(SIMPLELINK_SDK)/source/ti/devices/$(DEVICE)/inc \
    -I$(SIMPLELINK_SDK)/source/ti/devices/$(DEVICE)/driverlib \
    -I$(SIMPLELINK_SDK)/source/ti/drivers \
    -I$(SIMPLELINK_SDK)/kernel/freertos/builds/$(DEVICE)/release/ccs \
    -I$(FREERTOS)/Source/include \
    -I$(FREERTOS)/Source/portable/CCS/ARM_CM4F \
    -Isrc

LDFLAGS = \
    -mcpu=cortex-m4 -mfloat-abi=hard -mfpu=fpv4-sp-d16 -mthumb \
    -L$(SIMPLELINK_SDK)/source/ti/drivers/lib \
    -L$(SIMPLELINK_SDK)/source/ti/devices/$(DEVICE)/driverlib/bin/ccs \
    -L$(SIMPLELINK_SDK)/kernel/freertos/builds/$(DEVICE)/release/ccs \
    -Wl,-T,$(NAME).lds

LIBS = \
    -lti.drivers \
    -lti.drivers.rf \
    -ldriverlib \
    -lfreertos

SRC = \
    src/main.c \
    src/proto.c \
    src/radio.c \
    src/smartrf_settings_ieee.c \
    src/smartrf_settings_prop.c \
    src/ti_drivers_config.c \
    src/startup_cc1352p7.c

OBJ = $(SRC:.c=.o)

all: $(NAME).hex

$(NAME).out: $(OBJ)
	$(LD) $(LDFLAGS) -o $@ $(OBJ) $(LIBS)

$(NAME).hex: $(NAME).out
	$(HEX) -O ihex $< $@

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

flash: $(NAME).hex
	uniflash -ccxml LP-CC1352P7-1.ccxml -program $<

clean:
	rm -f $(OBJ) $(NAME).out $(NAME).hex

.PHONY: all flash clean
