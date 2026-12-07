// iotctl.c - one-shot command line control of /dev/iot_sensor
// Author: Mali Glemaud-Thesee
//
// Build: gcc -Wall -Wextra -O2 -o iotctl iotctl.c
//
// Usage:
//   iotctl sensor <0|1|2>      select temperature | humidity | pressure
//   iotctl units  <0|1>        Celsius | Fahrenheit (temperature sensor only)
//   iotctl range  <min> <max>  set the valid range
//   iotctl write  <value|auto> force a reading, or return to automatic
//   iotctl reset               clear the log buffer and the counters
//   iotctl read   [n]          take n readings (default 1)
//   iotctl log                 print /dev/iot_log

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/ioctl.h>

#define DEVICE_PATH "/dev/iot_sensor"
#define LOG_PATH    "/dev/iot_log"

#define IOC_MAGIC 'k'
struct iot_range {
	int min;
	int max;
};
#define IOC_SET_SENSOR _IOW(IOC_MAGIC, 1, int)
#define IOC_SET_UNITS  _IOW(IOC_MAGIC, 2, int)
#define IOC_SET_RANGE  _IOW(IOC_MAGIC, 3, struct iot_range)
#define IOC_RESET_LOG  _IO(IOC_MAGIC, 4)

static int open_sensor(void)
{
	int fd = open(DEVICE_PATH, O_RDWR);

	if (fd < 0) {
		perror("open " DEVICE_PATH);
		fprintf(stderr, "Is the module loaded?  sudo insmod iot_sensor.ko\n");
		exit(1);
	}
	return fd;
}

static int do_read(int fd, int n)
{
	char buf[128];
	int i, ok = 0, err = 0;

	for (i = 0; i < n; i++) {
		ssize_t r;

		lseek(fd, 0, SEEK_SET);
		r = read(fd, buf, sizeof(buf) - 1);
		if (r < 0) {
			printf("  read %-3d -> ERROR: %s\n", i + 1, strerror(errno));
			err++;
		} else {
			buf[r] = '\0';
			printf("  read %-3d -> %s", i + 1, buf);
			ok++;
		}
	}
	if (n > 1)
		printf("  (%d ok, %d simulated errors)\n", ok, err);
	return 0;
}

static int do_log(void)
{
	char buf[8192];
	int fd = open(LOG_PATH, O_RDONLY);
	ssize_t r;

	if (fd < 0) {
		perror("open " LOG_PATH);
		return 1;
	}
	r = read(fd, buf, sizeof(buf) - 1);
	if (r > 0) {
		buf[r] = '\0';
		fputs(buf, stdout);
	} else {
		printf("(log empty)\n");
	}
	close(fd);
	return 0;
}

int main(int argc, char **argv)
{
	int fd, rc = 0;

	if (argc < 2) {
		fprintf(stderr,
			"usage: %s sensor <0|1|2> | units <0|1> | range <min> <max>\n"
			"       %s write <value|auto> | reset | read [n] | log\n",
			argv[0], argv[0]);
		return 2;
	}

	if (!strcmp(argv[1], "log"))
		return do_log();

	fd = open_sensor();

	if (!strcmp(argv[1], "sensor") && argc == 3) {
		int v = atoi(argv[2]);

		if (ioctl(fd, IOC_SET_SENSOR, &v) < 0) {
			perror("IOC_SET_SENSOR");
			rc = 1;
		} else {
			static const char *n[] = { "temperature", "humidity", "pressure" };
			printf("sensor -> %s\n", v >= 0 && v <= 2 ? n[v] : "?");
		}
	} else if (!strcmp(argv[1], "units") && argc == 3) {
		int v = atoi(argv[2]);

		if (ioctl(fd, IOC_SET_UNITS, &v) < 0) {
			perror("IOC_SET_UNITS");
			rc = 1;
		} else {
			printf("units -> %s\n", v ? "Fahrenheit" : "Celsius");
		}
	} else if (!strcmp(argv[1], "range") && argc == 4) {
		struct iot_range r = { atoi(argv[2]), atoi(argv[3]) };

		if (ioctl(fd, IOC_SET_RANGE, &r) < 0) {
			perror("IOC_SET_RANGE");
			rc = 1;
		} else {
			printf("range -> %d to %d\n", r.min, r.max);
		}
	} else if (!strcmp(argv[1], "write") && argc == 3) {
		ssize_t w = write(fd, argv[2], strlen(argv[2]));

		if (w < 0) {
			printf("write \"%s\" -> REJECTED: %s\n", argv[2], strerror(errno));
			rc = 1;
		} else {
			printf("write \"%s\" -> accepted\n", argv[2]);
		}
	} else if (!strcmp(argv[1], "reset")) {
		if (ioctl(fd, IOC_RESET_LOG) < 0) {
			perror("IOC_RESET_LOG");
			rc = 1;
		} else {
			printf("log buffer and performance counters cleared\n");
		}
	} else if (!strcmp(argv[1], "read")) {
		do_read(fd, argc == 3 ? atoi(argv[2]) : 1);
	} else {
		fprintf(stderr, "unknown command: %s\n", argv[1]);
		rc = 2;
	}

	close(fd);
	return rc;
}
