obj-m += iot_sensor.o

KDIR := /lib/modules/$(shell uname -r)/build
PWD  := $(shell pwd)

all: module dashboard iotctl

module:
	make -C $(KDIR) M=$(PWD) modules

dashboard: dashboard.c
	gcc -Wall -Wextra -O2 -o dashboard dashboard.c

iotctl: iotctl.c
	gcc -Wall -Wextra -O2 -o iotctl iotctl.c

clean:
	make -C $(KDIR) M=$(PWD) clean
	rm -f dashboard iotctl

.PHONY: all module clean
