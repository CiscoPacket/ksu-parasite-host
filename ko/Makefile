KDIR := $(KDIR)
MDIR := $(realpath $(dir $(abspath $(lastword $(MAKEFILE_LIST)))))
ODIR := $(MDIR)
KMI := $(notdir $(patsubst %/,%,$(KDIR)))

ifeq ($(KMI),android17-6.18)
KBUILD_ARGS := M=$(MDIR) MO=$(ODIR)
else
KBUILD_ARGS := M=$(ODIR) src=$(MDIR)
endif

.PHONY: all clean

all:
	$(MAKE) -C $(KDIR) $(KBUILD_ARGS) modules -j$(shell nproc)

clean:
	$(MAKE) -C $(KDIR) $(KBUILD_ARGS) clean
