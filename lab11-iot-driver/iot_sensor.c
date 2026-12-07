// iot_sensor.c - Virtual multi-sensor IoT device driver
// Author: Mali Glemaud-Thesee
//
// Two character devices:
//   /dev/iot_sensor - read a sample, write a forced value, ioctl to configure
//   /dev/iot_log    - read the performance counters and the recent-reading log
//
// Build: make        Load: sudo insmod iot_sensor.ko        Unload: sudo rmmod iot_sensor

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/version.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/slab.h>
#include <linux/random.h>
#include <linux/uaccess.h>
#include <linux/semaphore.h>
#include <linux/ioctl.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/string.h>

#define DEVICE_NAME     "iot_sensor"
#define LOG_DEVICE_NAME "iot_log"
#define MAX_SIZE         64
#define MAX_LOG_ENTRIES  50
#define LOG_LINE         128
#define STATS_SIZE       512
#define LOG_BUF_BYTES    (MAX_LOG_ENTRIES * LOG_LINE + STATS_SIZE)

#define ERROR_PERCENT    5      /* simulated sensor failure rate */

/* ---- ioctl interface -------------------------------------------------
 * Renamed from the handout's `struct range` because <linux/range.h>
 * already defines a `struct range` in kernel space, which collides.
 * dashboard.c must use the same name and layout or the _IOW size encoded
 * in the command number will not match and ioctl() returns -ENOTTY.
 */
#define IOC_MAGIC 'k'
struct iot_range {
	int min;
	int max;
};

#define IOC_SET_SENSOR _IOW(IOC_MAGIC, 1, int)
#define IOC_SET_UNITS  _IOW(IOC_MAGIC, 2, int)
#define IOC_SET_RANGE  _IOW(IOC_MAGIC, 3, struct iot_range)
#define IOC_RESET_LOG  _IO(IOC_MAGIC, 4)          /* coding task 1 */

enum sensor_type { TEMP, HUMIDITY, PRESSURE };
enum temp_unit   { CELSIUS, FAHRENHEIT };

struct log_entry {
	char   data[MAX_SIZE];
	ktime_t timestamp;
};

struct iot_device {
	/* configuration */
	enum sensor_type type;
	enum temp_unit   unit;
	struct iot_range range;

	/* forced value set through write() */
	int forced_value;
	bool has_forced;

	/* ring buffer of recent readings */
	struct log_entry logs[MAX_LOG_ENTRIES];
	int log_index;                  /* next slot to write */
	int log_count;                  /* valid entries, saturates at MAX_LOG_ENTRIES */

	/* performance counters (coding task 3) */
	u64 read_count;                 /* successful reads */
	u64 error_count;                /* simulated failures */
	u64 total_read_ns;              /* summed latency of successful reads */
	u64 max_read_ns;

	/* one semaphore guards every field above */
	struct semaphore sem;

	struct cdev sensor_cdev;
	struct cdev log_cdev;
};

static struct iot_device device;
static dev_t sensor_dev_number, log_dev_number;
static struct class *sensor_class, *log_class;

/* class_create() lost its THIS_MODULE argument in 6.4. */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
#define IOT_CLASS_CREATE(name) class_create(name)
#else
#define IOT_CLASS_CREATE(name) class_create(THIS_MODULE, name)
#endif

/* ---------------------------------------------------------------------
 * Logging. Caller must hold device.sem.
 * ------------------------------------------------------------------ */
static void log_append(const char *text)
{
	struct log_entry *e = &device.logs[device.log_index];

	strscpy(e->data, text, MAX_SIZE);
	e->timestamp = ktime_get();
	device.log_index = (device.log_index + 1) % MAX_LOG_ENTRIES;
	if (device.log_count < MAX_LOG_ENTRIES)
		device.log_count++;
}

/* ---------------------------------------------------------------------
 * /dev/iot_sensor
 * ------------------------------------------------------------------ */
static int device_open(struct inode *inode, struct file *file)
{
	/* The handout held the semaphore from open() to release(). That makes
	 * the device single-session: the dashboard holds it open in a loop, so
	 * no second process can ever open it, and concurrency cannot be tested.
	 * Locking per operation instead keeps every critical section short and
	 * still guarantees mutual exclusion over the shared state.
	 */
	pr_info("iot_sensor: device opened\n");
	return 0;
}

static int device_release(struct inode *inode, struct file *file)
{
	pr_info("iot_sensor: device released\n");
	return 0;
}

static ssize_t device_read(struct file *filp, char __user *buffer,
			   size_t length, loff_t *offset)
{
	char data[MAX_SIZE];
	int value;
	u64 start_ns, elapsed_ns;
	ssize_t ret;

	/* One sample per read position. `cat` prints one reading and stops;
	 * the dashboard calls lseek(fd, 0, SEEK_SET) before each read.
	 */
	if (*offset > 0)
		return 0;

	start_ns = ktime_get_ns();

	if (down_interruptible(&device.sem))
		return -ERESTARTSYS;

	/* Simulated sensor failure. */
	if ((get_random_u32() % 100) < ERROR_PERCENT) {
		device.error_count++;
		log_append("ERROR: simulated sensor failure (-EIO)\n");
		up(&device.sem);
		pr_warn("iot_sensor: simulated sensor failure\n");
		return -EIO;
	}

	if (device.has_forced) {
		value = device.forced_value;
	} else {
		/* Cast to u32 before the modulo: get_random_u32() with a signed
		 * modulo could otherwise produce a value below range.min.
		 */
		u32 span = (u32)(device.range.max - device.range.min) + 1;

		value = device.range.min + (int)(get_random_u32() % span);
	}

	switch (device.type) {
	case TEMP:
		scnprintf(data, MAX_SIZE, "Temperature: %d %s\n", value,
			  device.unit == CELSIUS ? "C" : "F");
		break;
	case HUMIDITY:
		scnprintf(data, MAX_SIZE, "Humidity: %d%%\n", value);
		break;
	case PRESSURE:
		scnprintf(data, MAX_SIZE, "Pressure: %d hPa\n", value);
		break;
	default:
		scnprintf(data, MAX_SIZE, "Unknown sensor\n");
		break;
	}

	log_append(data);

	elapsed_ns = ktime_get_ns() - start_ns;
	device.read_count++;
	device.total_read_ns += elapsed_ns;
	if (elapsed_ns > device.max_read_ns)
		device.max_read_ns = elapsed_ns;

	up(&device.sem);

	/* simple_read_from_buffer handles the offset and the end-of-data case.
	 * The handout computed `len - *offset` by hand, which underflows to a
	 * huge size_t once the offset passes the length.
	 */
	ret = simple_read_from_buffer(buffer, length, offset, data, strlen(data));
	return ret;
}

/* Coding task 2: validate written values against the configured range. */
static ssize_t device_write(struct file *filp, const char __user *buffer,
			    size_t length, loff_t *offset)
{
	char data[MAX_SIZE];
	size_t n = min(length, (size_t)(MAX_SIZE - 1));   /* -1 leaves room for NUL */
	int value, err;

	if (length == 0)
		return 0;

	if (copy_from_user(data, buffer, n))
		return -EFAULT;
	data[n] = '\0';                                    /* the handout wrote data[MAX_SIZE] */

	if (down_interruptible(&device.sem))
		return -ERESTARTSYS;

	/* "auto" returns the device to generating random samples. */
	if (strncmp(data, "auto", 4) == 0) {
		device.has_forced = false;
		log_append("WRITE: forced value cleared, auto mode\n");
		up(&device.sem);
		pr_info("iot_sensor: forced value cleared\n");
		return length;
	}

	err = kstrtoint(strim(data), 10, &value);
	if (err) {
		up(&device.sem);
		pr_warn("iot_sensor: write rejected, not an integer: %s\n", data);
		return -EINVAL;
	}

	if (value < device.range.min || value > device.range.max) {
		char msg[MAX_SIZE];

		scnprintf(msg, MAX_SIZE, "WRITE REJECTED: %d outside [%d,%d]\n",
			  value, device.range.min, device.range.max);
		log_append(msg);
		up(&device.sem);
		pr_warn("iot_sensor: write %d outside configured range [%d,%d]\n",
			value, device.range.min, device.range.max);
		return -EINVAL;
	}

	device.forced_value = value;
	device.has_forced = true;
	{
		char msg[MAX_SIZE];

		scnprintf(msg, MAX_SIZE, "WRITE: forced value set to %d\n", value);
		log_append(msg);
	}
	up(&device.sem);

	pr_info("iot_sensor: forced value set to %d\n", value);
	return length;
}

static long device_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct iot_range new_range;
	int v;
	long ret = 0;

	if (_IOC_TYPE(cmd) != IOC_MAGIC)
		return -ENOTTY;

	if (down_interruptible(&device.sem))
		return -ERESTARTSYS;

	switch (cmd) {
	case IOC_SET_SENSOR:
		/* The handout had `copy_from_user(& Sensor, ...)` — an undeclared
		 * identifier, so the file did not compile.
		 */
		if (copy_from_user(&v, (int __user *)arg, sizeof(int))) {
			ret = -EFAULT;
			break;
		}
		if (v < TEMP || v > PRESSURE) {
			ret = -EINVAL;
			break;
		}
		device.type = v;
		device.has_forced = false;        /* old forced value may be out of range */
		/* Move to that sensor's natural range so a switch is usable at once. */
		if (v == TEMP) {
			/* The range below is the Celsius span, so the unit has to
			 * come back with it; otherwise a prior switch to Fahrenheit
			 * leaves readings labelled F inside a 0-50 C range.
			 */
			device.unit = CELSIUS;
			device.range.min = 0;
			device.range.max = 50;
		} else if (v == HUMIDITY) {
			device.range.min = 0;
			device.range.max = 100;
		} else {
			device.range.min = 900;
			device.range.max = 1100;
		}
		pr_info("iot_sensor: sensor type set to %d\n", v);
		break;

	case IOC_SET_UNITS:
		if (copy_from_user(&v, (int __user *)arg, sizeof(int))) {
			ret = -EFAULT;
			break;
		}
		if (device.type != TEMP || v < CELSIUS || v > FAHRENHEIT) {
			ret = -EINVAL;
			break;
		}
		device.unit = v;
		/* Celsius 0-50 is Fahrenheit 32-122, per the device specification. */
		if (v == FAHRENHEIT) {
			device.range.min = 32;
			device.range.max = 122;
		} else {
			device.range.min = 0;
			device.range.max = 50;
		}
		device.has_forced = false;
		pr_info("iot_sensor: units set to %s\n", v == CELSIUS ? "C" : "F");
		break;

	case IOC_SET_RANGE:
		if (copy_from_user(&new_range, (struct iot_range __user *)arg,
				   sizeof(new_range))) {
			ret = -EFAULT;
			break;
		}
		if (new_range.min >= new_range.max) {
			ret = -EINVAL;
			break;
		}
		device.range = new_range;
		device.has_forced = false;
		pr_info("iot_sensor: range set to [%d,%d]\n",
			new_range.min, new_range.max);
		break;

	case IOC_RESET_LOG:                        /* coding task 1 */
		memset(device.logs, 0, sizeof(device.logs));
		device.log_index = 0;
		device.log_count = 0;
		device.read_count = 0;
		device.error_count = 0;
		device.total_read_ns = 0;
		device.max_read_ns = 0;
		pr_info("iot_sensor: log buffer and counters reset\n");
		break;

	default:
		ret = -ENOTTY;
		break;
	}

	up(&device.sem);
	return ret;
}

/* ---------------------------------------------------------------------
 * /dev/iot_log  — performance counters followed by the reading log
 * ------------------------------------------------------------------ */
static ssize_t log_read(struct file *filp, char __user *buffer,
			size_t length, loff_t *offset)
{
	char *buf;
	int len = 0, i, start;
	u64 avg_ns = 0, total;
	ssize_t ret;

	/* 50 entries will not fit on the kernel stack, so allocate. The
	 * handout used a 1024-byte stack array for 50 x 64-byte entries.
	 */
	buf = kmalloc(LOG_BUF_BYTES, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;

	if (down_interruptible(&device.sem)) {
		kfree(buf);
		return -ERESTARTSYS;
	}

	/* div64_u64 takes a 64-bit divisor; div_u64 would truncate it to 32 bits. */
	if (device.read_count)
		avg_ns = div64_u64(device.total_read_ns, device.read_count);
	total = device.read_count + device.error_count;

	/* No floating point in kernel space: split nanoseconds by hand. */
	len += scnprintf(buf + len, LOG_BUF_BYTES - len,
			 "=== Performance Counters ===\n"
			 "Successful reads : %llu\n"
			 "Simulated errors : %llu\n"
			 "Error rate       : %llu.%02llu%%\n"
			 "Avg read latency : %llu.%03llu us\n"
			 "Max read latency : %llu.%03llu us\n"
			 "=== Recent Readings (%d) ===\n",
			 device.read_count,
			 device.error_count,
			 total ? div64_u64(device.error_count * 10000, total) / 100 : 0,
			 total ? div64_u64(device.error_count * 10000, total) % 100 : 0,
			 div_u64(avg_ns, 1000), avg_ns % 1000,
			 div_u64(device.max_read_ns, 1000), device.max_read_ns % 1000,
			 device.log_count);

	/* Walk the ring oldest-first. */
	start = (device.log_count == MAX_LOG_ENTRIES) ? device.log_index : 0;
	for (i = 0; i < device.log_count && len < LOG_BUF_BYTES - LOG_LINE; i++) {
		struct log_entry *e = &device.logs[(start + i) % MAX_LOG_ENTRIES];

		len += scnprintf(buf + len, LOG_BUF_BYTES - len, "[%lld ms] %s",
				 ktime_to_ms(e->timestamp), e->data);
	}

	up(&device.sem);

	ret = simple_read_from_buffer(buffer, length, offset, buf, len);
	kfree(buf);
	return ret;
}

/* .owner is required. Without it the module can be unloaded while a
 * process still holds the device open, which panics the kernel.
 */
static const struct file_operations sensor_fops = {
	.owner          = THIS_MODULE,
	.open           = device_open,
	.release        = device_release,
	.read           = device_read,
	.write          = device_write,
	.unlocked_ioctl = device_ioctl,
	.llseek         = default_llseek,
};

static const struct file_operations log_fops = {
	.owner  = THIS_MODULE,
	.read   = log_read,
	.llseek = default_llseek,
};

/* ---------------------------------------------------------------------
 * Module init / exit
 * ------------------------------------------------------------------ */
static int __init iot_sensor_init(void)
{
	int ret;

	sema_init(&device.sem, 1);
	device.type = TEMP;
	device.unit = CELSIUS;
	device.range.min = 0;
	device.range.max = 50;
	device.log_index = 0;
	device.log_count = 0;
	device.has_forced = false;

	ret = alloc_chrdev_region(&sensor_dev_number, 0, 1, DEVICE_NAME);
	if (ret < 0) {
		pr_err("iot_sensor: failed to allocate sensor major\n");
		return ret;
	}

	cdev_init(&device.sensor_cdev, &sensor_fops);
	device.sensor_cdev.owner = THIS_MODULE;
	ret = cdev_add(&device.sensor_cdev, sensor_dev_number, 1);
	if (ret < 0)
		goto err_sensor_cdev;

	sensor_class = IOT_CLASS_CREATE(DEVICE_NAME);
	if (IS_ERR(sensor_class)) {
		ret = PTR_ERR(sensor_class);
		goto err_sensor_class;
	}

	if (IS_ERR(device_create(sensor_class, NULL, sensor_dev_number,
				 NULL, DEVICE_NAME))) {
		ret = -ENODEV;
		goto err_sensor_device;
	}

	ret = alloc_chrdev_region(&log_dev_number, 0, 1, LOG_DEVICE_NAME);
	if (ret < 0)
		goto err_log_region;

	cdev_init(&device.log_cdev, &log_fops);
	device.log_cdev.owner = THIS_MODULE;
	ret = cdev_add(&device.log_cdev, log_dev_number, 1);
	if (ret < 0)
		goto err_log_cdev;

	log_class = IOT_CLASS_CREATE(LOG_DEVICE_NAME);
	if (IS_ERR(log_class)) {
		ret = PTR_ERR(log_class);
		goto err_log_class;
	}

	if (IS_ERR(device_create(log_class, NULL, log_dev_number,
				 NULL, LOG_DEVICE_NAME))) {
		ret = -ENODEV;
		goto err_log_device;
	}

	pr_info("iot_sensor: initialised, sensor major %d, log major %d\n",
		MAJOR(sensor_dev_number), MAJOR(log_dev_number));
	return 0;

err_log_device:
	class_destroy(log_class);
err_log_class:
	cdev_del(&device.log_cdev);
err_log_cdev:
	unregister_chrdev_region(log_dev_number, 1);
err_log_region:
	device_destroy(sensor_class, sensor_dev_number);
err_sensor_device:
	class_destroy(sensor_class);
err_sensor_class:
	cdev_del(&device.sensor_cdev);
err_sensor_cdev:
	unregister_chrdev_region(sensor_dev_number, 1);
	return ret;
}

static void __exit iot_sensor_exit(void)
{
	device_destroy(log_class, log_dev_number);
	class_destroy(log_class);
	cdev_del(&device.log_cdev);
	unregister_chrdev_region(log_dev_number, 1);

	device_destroy(sensor_class, sensor_dev_number);
	class_destroy(sensor_class);
	cdev_del(&device.sensor_cdev);
	unregister_chrdev_region(sensor_dev_number, 1);

	pr_info("iot_sensor: unloaded\n");
}

module_init(iot_sensor_init);
module_exit(iot_sensor_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Mali Glemaud-Thesee");
MODULE_DESCRIPTION("Advanced Virtual IoT Multi-Sensor Driver");
MODULE_VERSION("1.0");
