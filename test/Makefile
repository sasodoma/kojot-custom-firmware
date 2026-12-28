# Host-side tests (Linux, gcc). Not part of the firmware build.
# make BOARD=f28 builds them with the F28 flash layout (default f29).
BOARD ?= f29
SRC = ../src
CFLAGS = -O1 -g -DHOST_TEST -DBOARD_$(shell echo $(BOARD) | tr a-z A-Z) -I$(SRC) -fno-builtin -w

all: tapserver swtest bootsim dhcptest cfgtest sfptest

tapserver: tapserver.c $(SRC)/net.c $(SRC)/tcp.c $(SRC)/tftp.c $(SRC)/http.c $(SRC)/cfgtext.c $(SRC)/fmt.c $(SRC)/config.c $(SRC)/web_data.c \
           $(SRC)/fwupdate.c $(SRC)/bootsel.c $(SRC)/sfp.c fakesfp.c hostflash.c
	gcc $(CFLAGS) -o $@ $^

swtest: swtest.c $(SRC)/switch.c $(SRC)/config.c $(SRC)/fmt.c hostflash.c
	gcc $(CFLAGS) -o $@ $^

bootsim: bootsim.c $(SRC)/bootsel.c
	gcc $(CFLAGS) -o $@ $^

dhcptest: dhcptest.c $(SRC)/net.c $(SRC)/config.c $(SRC)/fmt.c hostflash.c
	gcc $(CFLAGS) -o $@ $^

cfgtest: cfgtest.c $(SRC)/config.c $(SRC)/cfgtext.c $(SRC)/fmt.c
	gcc $(CFLAGS) -o $@ $^

sfptest: sfptest.c $(SRC)/sfp.c fakesfp.c
	gcc $(CFLAGS) -o $@ $^

clean:
	rm -f tapserver swtest bootsim dhcptest cfgtest sfptest
