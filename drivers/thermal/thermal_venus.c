// SPDX-License-Identifier: GPL-2.0-only
/* Multiple Lahaina thermal zones can share one sensor and its IRQ window. */
#include <linux/completion.h>
#include <linux/device.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/refcount.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/thermal.h>

#include "thermal_core.h"

struct venus_sensor;
struct venus_zone {
	struct venus_sensor *sensor;
	struct device_node *np;
	struct thermal_zone_device *tz;
	bool enabled;
	int low, high;
	/* The thermal core retains this name in its copied zone parameters. */
	char governor_name[THERMAL_NAME_LENGTH];
};

struct venus_sensor {
	struct list_head list;
	struct device *dev;
	const struct thermal_zone_of_device_ops *ops;
	void *data;
	struct mutex window_lock;
	struct mutex event_lock;
	refcount_t users;
	struct completion drained;
	unsigned int count;
	int low, high;
	struct venus_zone zones[];
};

static LIST_HEAD(venus_sensors);
static DEFINE_MUTEX(venus_sensors_lock);

static int venus_get_temp(struct thermal_zone_device *tz, int *temp)
{
	struct venus_zone *zone = thermal_zone_device_priv(tz);

	return zone->sensor->ops->get_temp(zone->sensor->data, temp);
}

static int venus_program_window(struct venus_sensor *sensor)
{
	int low = -INT_MAX, high = INT_MAX;
	unsigned int i;
	int ret;

	lockdep_assert_held(&sensor->window_lock);
	for (i = 0; i < sensor->count; i++) {
		struct venus_zone *zone = &sensor->zones[i];

		if (zone->enabled) {
			low = max(low, zone->low);
			high = min(high, zone->high);
		}
	}
	if (!sensor->ops->set_trips || (low == sensor->low && high == sensor->high))
		return 0;
	if (low >= high)
		return -ERANGE;

	ret = sensor->ops->set_trips(sensor->data, low, high);
	if (!ret) {
		sensor->low = low;
		sensor->high = high;
	}
	return ret;
}

static int venus_set_trips(struct thermal_zone_device *tz, int low, int high)
{
	struct venus_zone *zone = thermal_zone_device_priv(tz);
	struct venus_sensor *sensor = zone->sensor;

	guard(mutex)(&sensor->window_lock);
	zone->low = low;
	zone->high = high;
	return venus_program_window(sensor);
}

static int venus_set_mode(struct thermal_zone_device *tz, enum thermal_device_mode mode)
{
	struct venus_zone *zone = thermal_zone_device_priv(tz);
	struct venus_sensor *sensor = zone->sensor;
	bool previous;
	int ret;

	guard(mutex)(&sensor->window_lock);
	previous = zone->enabled;
	zone->enabled = mode == THERMAL_DEVICE_ENABLED;
	ret = venus_program_window(sensor);
	if (ret)
		zone->enabled = previous;
	return ret;
}

static int venus_set_emul_temp(struct thermal_zone_device *tz, int temp)
{
	struct venus_zone *z = thermal_zone_device_priv(tz);

	return z->sensor->ops->set_emul_temp(z->sensor->data, temp);
}

static int venus_set_trip_temp(struct thermal_zone_device *tz,
			       const struct thermal_trip *trip, int temp)
{
	struct venus_zone *z = thermal_zone_device_priv(tz);

	return z->sensor->ops->set_trip_temp(z->sensor->data, thermal_zone_trip_id(tz, trip), temp);
}

static int venus_get_trend(struct thermal_zone_device *tz,
			   const struct thermal_trip *trip, enum thermal_trend *trend)
{
	struct venus_zone *z = thermal_zone_device_priv(tz);

	return z->sensor->ops->get_trend(z->sensor->data, thermal_zone_trip_id(tz, trip), trend);
}

static void venus_remove_zones(struct venus_sensor *sensor)
{
	unsigned int i = sensor->count;

	while (i--) {
		struct venus_zone *z = &sensor->zones[i];

		of_node_put(z->np);
		if (z->tz) {
			thermal_zone_device_disable(z->tz);
			thermal_zone_device_unregister(z->tz);
		}
	}
}

static void venus_sensor_put(struct venus_sensor *sensor)
{
	if (refcount_dec_and_test(&sensor->users))
		complete(&sensor->drained);
}

static void venus_release_sensor(struct device *dev, void *resource)
{
	struct venus_sensor *sensor = resource;

	mutex_lock(&venus_sensors_lock);
	list_del(&sensor->list);
	mutex_unlock(&venus_sensors_lock);
	venus_sensor_put(sensor);
	wait_for_completion(&sensor->drained);
	venus_remove_zones(sensor);
}

static int venus_sensor_matches(struct device_node *np, struct device_node *sensor, int id)
{
	struct of_phandle_args args;
	int count = of_count_phandle_with_args(np, "thermal-sensors", "#thermal-sensor-cells");
	int i;

	if (count == -ENOENT)
		return 0;
	if (count < 0)
		return count;
	for (i = 0; i < count; i++) {
		bool match;
		int ret = of_parse_phandle_with_args(np, "thermal-sensors", "#thermal-sensor-cells",
						     i, &args);

		if (ret)
			return ret;
		match = args.np == sensor && id == (args.args_count ? args.args[0] : 0);
		of_node_put(args.np);
		if (match)
			return count == 1 ? 1 : -EOPNOTSUPP;
	}
	return 0;
}

static int venus_parse_governor(struct venus_zone *zone)
{
	const char *name;
	int ret;

	if (!IS_ENABLED(CONFIG_QTI_THERMAL) ||
	    !of_property_present(zone->np, "thermal-governor"))
		return 0;

	ret = of_property_read_string(zone->np, "thermal-governor", &name);
	if (ret)
		return ret;
	if (!name[0])
		return -EINVAL;

	ret = strscpy(zone->governor_name, name, sizeof(zone->governor_name));
	return ret < 0 ? ret : 0;
}

struct thermal_zone_device *thermal_zone_of_sensor_register(struct device *dev,
		int id, void *data, const struct thermal_zone_of_device_ops *ops)
{
	struct device_node *root __free(device_node) = of_find_node_by_name(NULL, "thermal-zones");
	struct thermal_zone_device_ops zone_ops = { .get_temp = venus_get_temp,
						   .change_mode = venus_set_mode };
	struct venus_sensor *sensor;
	unsigned int capacity, i;
	int ret;

	if (!root || !dev->of_node)
		return ERR_PTR(-ENODEV);
	if (!ops || !ops->get_temp)
		return ERR_PTR(-EINVAL);
	capacity = of_get_available_child_count(root);
	sensor = devres_alloc(venus_release_sensor, struct_size(sensor, zones, capacity), GFP_KERNEL);
	if (!sensor)
		return ERR_PTR(-ENOMEM);
	sensor->dev = dev;
	sensor->ops = ops;
	sensor->data = data;
	sensor->low = -INT_MAX;
	sensor->high = INT_MAX;
	mutex_init(&sensor->window_lock);
	mutex_init(&sensor->event_lock);
	refcount_set(&sensor->users, 1);
	init_completion(&sensor->drained);

	for_each_available_child_of_node_scoped(root, np) {
		struct venus_zone *z;

		ret = venus_sensor_matches(np, dev->of_node, id);
		if (ret < 0)
			goto fail;
		if (!ret)
			continue;
		if (sensor->count >= capacity) {
			ret = -EAGAIN;
			goto fail;
		}
		z = &sensor->zones[sensor->count++];
		z->sensor = sensor;
		z->np = of_node_get(np);
		z->low = -INT_MAX;
		z->high = INT_MAX;
		ret = venus_parse_governor(z);
		if (ret) {
			dev_err(dev, "Invalid thermal-governor for %pOF: %d\n",
				np, ret);
			goto fail;
		}
	}
	if (!sensor->count) {
		ret = -ENODEV;
		goto fail;
	}

	if (ops->set_trips)
		zone_ops.set_trips = venus_set_trips;
	if (ops->set_emul_temp)
		zone_ops.set_emul_temp = venus_set_emul_temp;
	if (ops->set_trip_temp)
		zone_ops.set_trip_temp = venus_set_trip_temp;
	if (ops->get_trend)
		zone_ops.get_trend = venus_get_trend;
	for (i = 0; i < sensor->count; i++) {
		struct venus_zone *z = &sensor->zones[i];
		struct thermal_zone_device *tz;

		tz = thermal_of_register_node(z->np, z, &zone_ops,
				z->governor_name[0] ? z->governor_name : NULL);
		z->np = NULL;
		if (IS_ERR(tz)) {
			ret = PTR_ERR(tz);
			goto fail;
		}
		z->tz = tz;
	}
	mutex_lock(&venus_sensors_lock);
	list_add(&sensor->list, &venus_sensors);
	mutex_unlock(&venus_sensors_lock);
	devres_add(dev, sensor);
	return sensor->zones[0].tz;
fail:
	venus_remove_zones(sensor);
	devres_free(sensor);
	return ERR_PTR(ret);
}
EXPORT_SYMBOL_GPL(thermal_zone_of_sensor_register);

struct thermal_zone_device *devm_thermal_zone_of_sensor_register(struct device *dev,
		int id, void *data, const struct thermal_zone_of_device_ops *ops)
{
	return thermal_zone_of_sensor_register(dev, id, data, ops);
}
EXPORT_SYMBOL_GPL(devm_thermal_zone_of_sensor_register);

static int venus_match_resource(struct device *dev, void *resource, void *tz)
{
	struct venus_sensor *sensor = resource;

	return sensor->zones[0].tz == tz;
}

void thermal_zone_of_sensor_unregister(struct device *dev, struct thermal_zone_device *tz)
{
	if (!IS_ERR_OR_NULL(tz))
		devres_release(dev, venus_release_sensor, venus_match_resource, tz);
}
EXPORT_SYMBOL_GPL(thermal_zone_of_sensor_unregister);

void devm_thermal_zone_of_sensor_unregister(struct device *dev, struct thermal_zone_device *tz)
{
	thermal_zone_of_sensor_unregister(dev, tz);
}
EXPORT_SYMBOL_GPL(devm_thermal_zone_of_sensor_unregister);

static void venus_update_zones(struct device *dev, struct thermal_zone_device *tz, const int *sample)
{
	struct venus_sensor *sensor;
	unsigned int i;

	mutex_lock(&venus_sensors_lock);
	list_for_each_entry(sensor, &venus_sensors, list) {
		if (sensor->dev != dev || sensor->zones[0].tz != tz)
			continue;
		refcount_inc(&sensor->users);
		mutex_unlock(&venus_sensors_lock);
		mutex_lock(&sensor->event_lock);
		for (i = 0; i < sensor->count; i++) {
			if (sample)
				venus_thermal_update_sample(sensor->zones[i].tz, *sample);
			else
				thermal_zone_device_update(sensor->zones[i].tz, THERMAL_EVENT_UNSPECIFIED);
		}
		mutex_unlock(&sensor->event_lock);
		venus_sensor_put(sensor);
		return;
	}
	mutex_unlock(&venus_sensors_lock);
}

void of_thermal_handle_trip_temp(struct device *dev, struct thermal_zone_device *tz, int temp)
{
	venus_update_zones(dev, tz, &temp);
}
EXPORT_SYMBOL_GPL(of_thermal_handle_trip_temp);

void of_thermal_handle_trip(struct device *dev, struct thermal_zone_device *tz)
{
	venus_update_zones(dev, tz, NULL);
}
EXPORT_SYMBOL_GPL(of_thermal_handle_trip);
