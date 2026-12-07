// dashboard.c - user-space dashboard for the virtual IoT sensor device
// Author: Mali Glemaud-Thesee
//
// Build: gcc -Wall -Wextra -O2 -o dashboard dashboard.c
// Run:   ./dashboard                 (interactive menu)
//        ./dashboard -s 1 -n 20      (humidity, 20 samples, then exit)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <sys/ioctl.h>

#define DEVICE_PATH "/dev/iot_sensor"
#define LOG_PATH    "/dev/iot_log"
#define BUFFER_SIZE 128
#define LOG_SIZE    8192

/* Must match iot_sensor.c exactly. The _IOW macro encodes sizeof(), so a
 * mismatched struct makes every ioctl() fail with -ENOTTY.
 */
#define IOC_MAGIC 'k'
struct iot_range {
	int min;
	int max;
};
#define IOC_SET_SENSOR _IOW(IOC_MAGIC, 1, int)
#define IOC_SET_UNITS  _IOW(IOC_MAGIC, 2, int)
#define IOC_SET_RANGE  _IOW(IOC_MAGIC, 3, struct iot_range)
#define IOC_RESET_LOG  _IO(IOC_MAGIC, 4)

static const char *sensor_names[] = { "Temperature", "Humidity", "Pressure" };
static const char *unit_names[]   = { "Celsius", "Fahrenheit" };

/* session statistics kept by the dashboard */
static long   stat_reads, stat_errors;
static double stat_total_ms, stat_max_ms;

static int    cur_sensor = 0;
static int    cur_unit   = 0;
static struct iot_range cur_range = { 0, 50 };

static double now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000.0 + t.tv_nsec / 1000000.0;
}

/* Read one sample. Returns bytes read, or -1 on a simulated failure. */
static ssize_t sample(int fd, char *buf, size_t n, double *ms)
{
	double t0, t1;
	ssize_t r;

	/* Essential: the driver serves one sample per file position, so the
	 * offset must be rewound or the second read onward returns 0 bytes.
	 */
	if (lseek(fd, 0, SEEK_SET) < 0)
		perror("lseek");

	t0 = now_ms();
	r  = read(fd, buf, n - 1);
	t1 = now_ms();
	*ms = t1 - t0;

	if (r < 0) {
		stat_errors++;
		return -1;
	}
	buf[r] = '\0';
	stat_reads++;
	stat_total_ms += *ms;
	if (*ms > stat_max_ms)
		stat_max_ms = *ms;
	return r;
}

static void show_log(int log_fd, int max_lines)
{
	static char buf[LOG_SIZE];
	ssize_t r;
	int lines = 0;
	char *line, *save;

	if (lseek(log_fd, 0, SEEK_SET) < 0)
		perror("lseek log");

	r = read(log_fd, buf, sizeof(buf) - 1);
	if (r <= 0) {
		printf("  (log empty)\n");
		return;
	}
	buf[r] = '\0';

	/* The driver puts the performance counters first, then the readings.
	 * Print the counters in full and tail the readings.
	 */
	line = strtok_r(buf, "\n", &save);
	while (line) {
		if (strstr(line, "Recent Readings")) {
			printf("%s\n", line);
			lines = 0;
		} else if (line[0] == '[') {
			if (lines < max_lines) {
				printf("  %s\n", line);
				lines++;
			}
		} else {
			printf("%s\n", line);
		}
		line = strtok_r(NULL, "\n", &save);
	}
}

static void print_dashboard(int fd, int log_fd, int n_log)
{
	char buf[BUFFER_SIZE];
	double ms;
	ssize_t r;

	printf("\033[H\033[J");        /* clear screen */
	printf("=== IoT Sensor Dashboard ===\n");
	printf("Sensor Type : %s\n", sensor_names[cur_sensor]);
	if (cur_sensor == 0)
		printf("Units       : %s\n", unit_names[cur_unit]);
	printf("Range       : %d to %d\n", cur_range.min, cur_range.max);

	r = sample(fd, buf, sizeof(buf), &ms);
	if (r < 0)
		printf("Reading     : ERROR (%s)\n", strerror(errno));
	else
		printf("Reading     : %s", buf);
	printf("Read Latency: %.3f ms\n", ms);

	printf("\n--- Session Statistics ---\n");
	printf("Reads OK    : %ld\n", stat_reads);
	printf("Errors      : %ld\n", stat_errors);
	if (stat_reads + stat_errors > 0)
		printf("Error Rate  : %.1f%%\n",
		       100.0 * stat_errors / (stat_reads + stat_errors));
	if (stat_reads > 0)
		printf("Avg Latency : %.3f ms   (max %.3f ms)\n",
		       stat_total_ms / stat_reads, stat_max_ms);

	printf("\n--- Driver Log ---\n");
	show_log(log_fd, n_log);
}

static void set_sensor(int fd, int s)
{
	if (ioctl(fd, IOC_SET_SENSOR, &s) < 0) {
		perror("IOC_SET_SENSOR");
		return;
	}
	cur_sensor = s;
	cur_unit = 0;
	/* mirror the defaults the driver applies on a sensor change */
	if (s == 0)      { cur_range.min = 0;   cur_range.max = 50;   }
	else if (s == 1) { cur_range.min = 0;   cur_range.max = 100;  }
	else             { cur_range.min = 900; cur_range.max = 1100; }
	printf("Sensor set to %s, range %d-%d\n",
	       sensor_names[s], cur_range.min, cur_range.max);
}

static void set_units(int fd, int u)
{
	if (ioctl(fd, IOC_SET_UNITS, &u) < 0) {
		perror("IOC_SET_UNITS (temperature sensor only)");
		return;
	}
	cur_unit = u;
	if (u == 1) { cur_range.min = 32; cur_range.max = 122; }
	else        { cur_range.min = 0;  cur_range.max = 50;  }
	printf("Units set to %s, range %d-%d\n",
	       unit_names[u], cur_range.min, cur_range.max);
}

static void set_range(int fd, int lo, int hi)
{
	struct iot_range r = { lo, hi };

	if (ioctl(fd, IOC_SET_RANGE, &r) < 0) {
		perror("IOC_SET_RANGE");
		return;
	}
	cur_range = r;
	printf("Range set to %d-%d\n", lo, hi);
}

static void force_value(int fd, const char *text)
{
	ssize_t w = write(fd, text, strlen(text));

	if (w < 0)
		printf("Write rejected: %s   (value must be inside %d-%d)\n",
		       strerror(errno), cur_range.min, cur_range.max);
	else
		printf("Write accepted: %s\n", text);
}

static void reset_log(int fd)
{
	if (ioctl(fd, IOC_RESET_LOG) < 0) {
		perror("IOC_RESET_LOG");
		return;
	}
	stat_reads = stat_errors = 0;
	stat_total_ms = stat_max_ms = 0.0;
	printf("Driver log and performance counters reset\n");
}

static void menu(void)
{
	printf("\n");
	printf("  1  live view (10 refreshes)      5  set custom range\n");
	printf("  2  temperature sensor            6  force a value (write)\n");
	printf("  3  humidity sensor               7  clear forced value\n");
	printf("  4  pressure sensor               8  reset log + counters\n");
	printf("  c  Celsius     f  Fahrenheit     9  dump full log\n");
	printf("  q  quit\n");
	printf("choice> ");
	fflush(stdout);
}

int main(int argc, char **argv)
{
	int fd, log_fd, opt, batch = 0, want_sensor = -1;
	char line[64];

	while ((opt = getopt(argc, argv, "s:n:")) != -1) {
		if (opt == 's')
			want_sensor = atoi(optarg);
		else if (opt == 'n')
			batch = atoi(optarg);
	}

	fd = open(DEVICE_PATH, O_RDWR);
	if (fd < 0) {
		perror("open " DEVICE_PATH);
		fprintf(stderr, "Is the module loaded?  sudo insmod iot_sensor.ko\n");
		return 1;
	}
	log_fd = open(LOG_PATH, O_RDONLY);
	if (log_fd < 0) {
		perror("open " LOG_PATH);
		close(fd);
		return 1;
	}

	/* Start from a known configuration. */
	set_sensor(fd, want_sensor >= 0 && want_sensor <= 2 ? want_sensor : 0);

	if (batch > 0) {
		for (int i = 0; i < batch; i++) {
			print_dashboard(fd, log_fd, 10);
			if (i + 1 < batch)
				usleep(300000);
		}
		printf("\n");
		close(fd);
		close(log_fd);
		return 0;
	}

	for (;;) {
		menu();
		if (!fgets(line, sizeof(line), stdin))
			break;

		switch (line[0]) {
		case '1':
			for (int i = 0; i < 10; i++) {
				print_dashboard(fd, log_fd, 8);
				sleep(1);
			}
			break;
		case '2': set_sensor(fd, 0); break;
		case '3': set_sensor(fd, 1); break;
		case '4': set_sensor(fd, 2); break;
		case 'c': set_units(fd, 0);  break;
		case 'f': set_units(fd, 1);  break;
		case '5': {
			int lo, hi;

			printf("min max> ");
			fflush(stdout);
			if (fgets(line, sizeof(line), stdin) &&
			    sscanf(line, "%d %d", &lo, &hi) == 2)
				set_range(fd, lo, hi);
			else
				printf("Expected two integers\n");
			break;
		}
		case '6':
			printf("value> ");
			fflush(stdout);
			if (fgets(line, sizeof(line), stdin)) {
				line[strcspn(line, "\n")] = '\0';
				force_value(fd, line);
			}
			break;
		case '7': force_value(fd, "auto"); break;
		case '8': reset_log(fd); break;
		case '9': show_log(log_fd, 50);    break;
		case 'q': goto done;
		default:  break;
		}
	}
done:
	close(fd);
	close(log_fd);
	return 0;
}
