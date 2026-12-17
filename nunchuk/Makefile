ifneq ($(KERNELRELEASE),)
obj-m := nunchuk.o
else

KDIR := $(HOME)/linux-kernel-imx93-frdm-labs/src/linux
ARCH := arm64
CROSS_COMPILE := aarch64-linux-gnu-

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) modules

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) ARCH=$(ARCH) clean

endif
