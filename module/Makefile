obj-m += liquidrust_hid.o

KERNELRELEASE ?= $(shell uname -r)
KDIR ?= /lib/modules/$(KERNELRELEASE)/build
PWD := $(CURDIR)

ccflags-y += -Wall

.PHONY: all clean test test-vm

all:
	$(MAKE) -C $(KDIR) M=$(PWD) modules

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean

test:
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror tests/protocol.c -o tests/protocol
	./tests/protocol

test-vm:
	bash tests/run-vm.sh "$(KDIR)"
