// SPDX-License-Identifier: GPL-2.0-only
/* Xiaomi original 5.4 /sys/class/thermal/thermal_message ROM ABI
 * forward-ported to Android ACK 6.1. Keep all 14 stock attributes, the
 * timestamped board sensor sample (not fabricated), and thermal sysfs
 * consumer links. Built in before Xiaomi mi_thermal_interface notifier.
 */
#include <linux/atomic.h>
#include <linux/cpu_cooling.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/thermal.h>

#include "thermal_core.h"

#define CPU_LIMITS_PARAM_NUM 2

static atomic_t switch_mode = ATOMIC_INIT(-1);
static atomic_t balance_mode = ATOMIC_INIT(0);
static atomic_t temp_state = ATOMIC_INIT(0);
static atomic_t charger_mode = ATOMIC_INIT(-1);
static atomic_t modem_limit = ATOMIC_INIT(0);
static atomic_t market_download_limit = ATOMIC_INIT(0);
static atomic_t flash_state = ATOMIC_INIT(0);
static atomic_t wifi_limit = ATOMIC_INIT(0);
static atomic_t poor_modem_limit = ATOMIC_INIT(0);
static char boost_buf[128];
static const char *board_sensor;
static char board_sensor_temp[128];
/* Stock publication is every 10 s; expire a crashed/stalled producer. */
#define BOARD_SENSOR_MAX_AGE_NS (30ULL * NSEC_PER_SEC)
static u64 board_sensor_updated_ns;
static int board_sensor_error = -ENODATA;
static char board_sensor_second_temp[128];
static const char *ambient_sensor;
static int ambient_temp;
static bool ambient_valid;
static u64 ambient_updated_ns;
static atomic_t powersave_mode = ATOMIC_INIT(-1);
static atomic_t power_level = ATOMIC_INIT(-1);
static DEFINE_MUTEX(thermal_message_lock);

static ssize_t
thermal_sconfig_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%d\n", atomic_read(&switch_mode));
}

static ssize_t
thermal_sconfig_store(struct device *dev,
				      struct device_attribute *attr, const char *buf, size_t len)
{
	int val = -1;

	val = simple_strtol(buf, NULL, 10);

	atomic_set(&switch_mode, val);

	return len;
}

static DEVICE_ATTR(sconfig, 0664,
		   thermal_sconfig_show, thermal_sconfig_store);

static ssize_t
thermal_charger_temp_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%d\n", atomic_read(&charger_mode));
}

static ssize_t
thermal_charger_temp_store(struct device *dev,
				      struct device_attribute *attr, const char *buf, size_t len)
{
	int val = -1;

	val = simple_strtol(buf, NULL, 10);

	atomic_set(&charger_mode, val);

	return len;
}

static DEVICE_ATTR(charger_temp, 0664,
		   thermal_charger_temp_show, thermal_charger_temp_store);

static ssize_t
thermal_balance_mode_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%d\n", atomic_read(&balance_mode));
}

static ssize_t
thermal_balance_mode_store(struct device *dev,
				      struct device_attribute *attr, const char *buf, size_t len)
{
	int val = -1;

	val = simple_strtol(buf, NULL, 10);

	atomic_set(&balance_mode, val);

	return len;
}

static DEVICE_ATTR(balance_mode, 0664,
		   thermal_balance_mode_show, thermal_balance_mode_store);

/* These attributes relay userspace text; it must never be a format string. */
static ssize_t thermal_message_string_show(char *buf, const char *value)
{
	ssize_t ret;

	mutex_lock(&thermal_message_lock);
	ret = scnprintf(buf, PAGE_SIZE, "%s", value);
	mutex_unlock(&thermal_message_lock);

	return ret;
}

static ssize_t thermal_message_string_store(char *value, size_t capacity,
					   const char *buf, size_t len)
{
	if (len >= capacity)
		return -E2BIG;

	mutex_lock(&thermal_message_lock);
	memcpy(value, buf, len);
	value[len] = '\0';
	mutex_unlock(&thermal_message_lock);

	return len;
}

static ssize_t
thermal_boost_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	return thermal_message_string_show(buf, boost_buf);
}

static ssize_t
thermal_boost_store(struct device *dev,
				      struct device_attribute *attr, const char *buf, size_t len)
{
	return thermal_message_string_store(boost_buf, sizeof(boost_buf), buf, len);
}

static DEVICE_ATTR(boost, 0644,
		   thermal_boost_show, thermal_boost_store);

static ssize_t
thermal_temp_state_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%d\n", atomic_read(&temp_state));
}

static ssize_t
thermal_temp_state_store(struct device *dev,
				      struct device_attribute *attr, const char *buf, size_t len)
{
	int val = -1;

	val = simple_strtol(buf, NULL, 10);

	atomic_set(&temp_state, val);

	return len;
}

static DEVICE_ATTR(temp_state, 0664,
		   thermal_temp_state_show, thermal_temp_state_store);

static ssize_t
cpu_limits_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	return 0;
}

static ssize_t
cpu_limits_store(struct device *dev,
				      struct device_attribute *attr, const char *buf, size_t len)
{
	unsigned int cpu;
	unsigned int max;

	if (sscanf(buf, "cpu%u %u", &cpu, &max) != CPU_LIMITS_PARAM_NUM) {
		pr_err("input param error, can not prase param\n");
		return -EINVAL;
	}

	cpu_limits_set_level(cpu, max);

	return len;
}

static DEVICE_ATTR(cpu_limits, 0664,
		   cpu_limits_show, cpu_limits_store);

static ssize_t
thermal_board_sensor_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	if (!board_sensor)
		board_sensor = "invalid";

	return snprintf(buf, PAGE_SIZE, "%s", board_sensor);
}

static DEVICE_ATTR(board_sensor, 0664,
		thermal_board_sensor_show, NULL);

static ssize_t
thermal_board_sensor_temp_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	int temp, ret = thermal_message_get_board_temp(&temp);

	return ret ? ret : scnprintf(buf, PAGE_SIZE, "%d\n", temp);
}

static ssize_t
thermal_board_sensor_temp_store(struct device *dev,
		struct device_attribute *attr, const char *buf, size_t len)
{
	int temp;

	if (len >= sizeof(board_sensor_temp))
		return -E2BIG;
	mutex_lock(&thermal_message_lock);
	memcpy(board_sensor_temp, buf, len);
	board_sensor_temp[len] = '\0';
	board_sensor_error = !len ? -ENODATA : memchr(buf, '\0', len) ?
		-EINVAL : kstrtoint(board_sensor_temp, 10, &temp);
	board_sensor_updated_ns = ktime_get_boottime_ns();
	mutex_unlock(&thermal_message_lock);
	return len;
}

static DEVICE_ATTR(board_sensor_temp, 0664,
		thermal_board_sensor_temp_show, thermal_board_sensor_temp_store);

/* The MiCharge compatibility reader uses the same published mC sample. */
int thermal_message_get_board_temp(int *temp)
{
	int ret;

	if (!temp)
		return -EINVAL;
	mutex_lock(&thermal_message_lock);
	ret = board_sensor_error;
	if (!ret && ktime_get_boottime_ns() - board_sensor_updated_ns >
			BOARD_SENSOR_MAX_AGE_NS)
		ret = -ENODATA;
	if (!ret)
		ret = kstrtoint(board_sensor_temp, 10, temp);
	mutex_unlock(&thermal_message_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(thermal_message_get_board_temp);

static ssize_t
thermal_board_sensor_second_temp_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	return thermal_message_string_show(buf, board_sensor_second_temp);
}

static ssize_t
thermal_board_sensor_second_temp_store(struct device *dev,
		struct device_attribute *attr, const char *buf, size_t len)
{
	return thermal_message_string_store(board_sensor_second_temp,
					   sizeof(board_sensor_second_temp), buf, len);
}

static DEVICE_ATTR(board_sensor_second_temp, 0664,
		thermal_board_sensor_second_temp_show, thermal_board_sensor_second_temp_store);

static ssize_t
thermal_modem_limit_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%d\n", atomic_read(&modem_limit));
}
static ssize_t
thermal_modem_limit_store(struct device *dev,
				      struct device_attribute *attr, const char *buf, size_t len)
{
	int val = -1;

	val = simple_strtol(buf, NULL, 10);

	atomic_set(&modem_limit, val);
	return len;
}

static DEVICE_ATTR(modem_limit, 0664,
	   thermal_modem_limit_show, thermal_modem_limit_store);


static ssize_t
thermal_market_download_limit_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%d\n", atomic_read(&market_download_limit));
}
static ssize_t
thermal_market_download_limit_store(struct device *dev,
				      struct device_attribute *attr, const char *buf, size_t len)
{
	int val = -1;

	val = simple_strtol(buf, NULL, 10);

	atomic_set(&market_download_limit, val);
	return len;
}

static DEVICE_ATTR(market_download_limit, 0664,
	   thermal_market_download_limit_show, thermal_market_download_limit_store);

static ssize_t
thermal_flash_state_show(struct device *dev,
				      struct device_attribute *attr, char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%d\n", atomic_read(&flash_state));
}
static ssize_t
thermal_flash_state_store(struct device *dev,
				      struct device_attribute *attr, const char *buf, size_t len)
{
	int val = -1;
	val = simple_strtol(buf, NULL, 10);
	atomic_set(&flash_state, val);
	return len;
}

static DEVICE_ATTR(flash_state, 0664,
           thermal_flash_state_show, thermal_flash_state_store);

static ssize_t
thermal_wifi_limit_show(struct device *dev,
                                      struct device_attribute *attr, char *buf)
{
        return snprintf(buf, PAGE_SIZE, "%d\n", atomic_read(&wifi_limit));
}
static ssize_t
thermal_wifi_limit_store(struct device *dev,
                                      struct device_attribute *attr, const char *buf, size_t len)
{
        int val = -1;
        val = simple_strtol(buf, NULL, 10);
        atomic_set(&wifi_limit, val);
        return len;
}

static DEVICE_ATTR(wifi_limit, 0664,
	   thermal_wifi_limit_show, thermal_wifi_limit_store);

static ssize_t
thermal_poor_modem_limit_show(struct device *dev,
                                      struct device_attribute *attr, char *buf)
{
        return snprintf(buf, PAGE_SIZE, "%d\n", atomic_read(&poor_modem_limit));
}
static ssize_t
thermal_poor_modem_limit_store(struct device *dev,
                                      struct device_attribute *attr, const char *buf, size_t len)
{
        int val = -1;
        val = simple_strtol(buf, NULL, 10);
        atomic_set(&poor_modem_limit, val);
        return len;
}

static DEVICE_ATTR(poor_modem_limit, 0664,
           thermal_poor_modem_limit_show, thermal_poor_modem_limit_store);


/* The donor exposes a producer/consumer relay, not a synthetic sensor.
 * Require a fresh real sample before returning ambient temperature.
 */
static ssize_t ambient_sensor_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%s\n", ambient_sensor ?: "invalid");
}
static DEVICE_ATTR_RO(ambient_sensor);

static ssize_t ambient_sensor_temp_show(struct device *dev,
					struct device_attribute *attr, char *buf)
{
	ssize_t ret;

	mutex_lock(&thermal_message_lock);
	if (!ambient_valid || ktime_get_boottime_ns() - ambient_updated_ns >
	    BOARD_SENSOR_MAX_AGE_NS)
		ret = -ENODATA;
	else
		ret = sysfs_emit(buf, "%d\n", ambient_temp);
	mutex_unlock(&thermal_message_lock);
	return ret;
}

static ssize_t ambient_sensor_temp_store(struct device *dev,
					 struct device_attribute *attr,
					 const char *buf, size_t count)
{
	int temp, ret = kstrtoint(buf, 10, &temp);

	if (ret)
		return ret;
	if (temp < -100000 || temp > 150000)
		return -ERANGE;
	mutex_lock(&thermal_message_lock);
	ambient_temp = temp;
	ambient_updated_ns = ktime_get_boottime_ns();
	ambient_valid = true;
	mutex_unlock(&thermal_message_lock);
	sysfs_notify(&dev->kobj, NULL, "ambient_sensor_temp");
	return count;
}
static DEVICE_ATTR_RW(ambient_sensor_temp);

static ssize_t powersave_mode_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", atomic_read(&powersave_mode));
}

static ssize_t powersave_mode_store(struct device *dev,
				   struct device_attribute *attr,
				   const char *buf, size_t count)
{
	int value, ret = kstrtoint(buf, 10, &value);

	if (ret)
		return ret;
	if (value < -1)
		return -EINVAL;
	atomic_set(&powersave_mode, value);
	sysfs_notify(&dev->kobj, NULL, "powersave_mode");
	return count;
}
static DEVICE_ATTR_RW(powersave_mode);

static ssize_t power_level_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", atomic_read(&power_level));
}

static ssize_t power_level_store(struct device *dev,
				 struct device_attribute *attr,
				 const char *buf, size_t count)
{
	int value, ret = kstrtoint(buf, 10, &value);

	if (ret)
		return ret;
	if (value < -1)
		return -EINVAL;
	atomic_set(&power_level, value);
	sysfs_notify(&dev->kobj, NULL, "power_level");
	return count;
}
static DEVICE_ATTR_RW(power_level);

static struct attribute *xiaomi_power_save_attrs[] = {
	&dev_attr_powersave_mode.attr,
	&dev_attr_power_level.attr,
	NULL,
};
ATTRIBUTE_GROUPS(xiaomi_power_save);

/* The native ACK 6.1 thermal core owns the class; this vendor device
 * is created after postcore_initcall(thermal_init) before module_init.
 */
struct device *thermal_message_dev;
EXPORT_SYMBOL_GPL(thermal_message_dev);

static struct attribute *xiaomi_thermal_message_attrs[] = {
	&dev_attr_sconfig.attr,
	&dev_attr_balance_mode.attr,
	&dev_attr_boost.attr,
	&dev_attr_temp_state.attr,
	&dev_attr_cpu_limits.attr,
	&dev_attr_board_sensor.attr,
	&dev_attr_board_sensor_temp.attr,
	&dev_attr_board_sensor_second_temp.attr,
	&dev_attr_ambient_sensor.attr,
	&dev_attr_ambient_sensor_temp.attr,
	&dev_attr_charger_temp.attr,
	&dev_attr_modem_limit.attr,
	&dev_attr_market_download_limit.attr,
	&dev_attr_flash_state.attr,
	&dev_attr_wifi_limit.attr,
	&dev_attr_poor_modem_limit.attr,
	NULL,
};
ATTRIBUTE_GROUPS(xiaomi_thermal_message);

static int __init mi_thermal_message_init(void)
{
	struct device_node *np;
	struct device *power_save;
	const char *name;

	np = of_find_node_by_name(NULL, "thermal-message");
	if (np) {
		if (!of_property_read_string(np, "board-sensor", &name))
			board_sensor = name;
		if (!of_property_read_string(np, "ambient-sensor", &name))
			ambient_sensor = name;
		of_node_put(np);
	}
	if (!board_sensor)
		board_sensor = "invalid";

	if (!venus_thermal_class())
		return -ENODEV;
	thermal_message_dev = device_create_with_groups(venus_thermal_class(), NULL,
		0, NULL, xiaomi_thermal_message_groups, "thermal_message");
	if (IS_ERR(thermal_message_dev)) {
		int err = PTR_ERR(thermal_message_dev);

		thermal_message_dev = NULL;
		pr_err("Xiaomi thermal_message sysfs device failed: %d\n", err);
		return err;
	}
	power_save = device_create_with_groups(venus_thermal_class(), NULL, 0,
				NULL, xiaomi_power_save_groups, "power_save");
	if (IS_ERR(power_save))
		pr_warn("Xiaomi power_save ABI registration failed: %ld\n",
			PTR_ERR(power_save));
	pr_info("Xiaomi thermal_message ABI registered, board sensor: %s\n",
		board_sensor);
	return 0;
}
subsys_initcall(mi_thermal_message_init);
