// SPDX-License-Identifier: GPL-2.0-only
/*
 * Board description corrections for the verified Venus K2 CN MP population.
 * Preserve the bootloader DTBO and correct only the early in-memory OF tree.
 * This is a board population quirk, not generic PMIC presence detection.
 */
#include <linux/ctype.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/string.h>

#define VENUS_SPMI "/soc/qcom,spmi@c440000"
#define VENUS_PMR VENUS_SPMI "/qcom,pmr735b@5"
#define VENUS_ADC VENUS_SPMI "/qcom,pmk8350@0/vadc@3100"
#define VENUS_DEBUG "/soc/qcom,spmi-debug@6b12000"

struct venus_id_token {
	const char *key;
	const char *value;
	bool required;
};

static const struct venus_id_token venus_id_tokens[] __initconst = {
	{ "androidboot.hardware.sku", "venus", true },
	{ "androidboot.hwc", "CN", true },
	{ "androidboot.hwlevel", "MP", true },
	{ "androidboot.hwversion", "3.9.0", true },
	{ "hwid.project", "3", true },
	{ "hwid.hwid_value", "589824", true },
	/* If the second SKU spelling exists, it must agree and be unique. */
	{ "androidboot.product.hardware.sku", "venus", false },
};

static bool __init venus_cmdline_matches(void)
{
	bool seen[ARRAY_SIZE(venus_id_tokens)] = {};
	const char *p = saved_command_line, *end;
	size_t i, len, keylen, vallen;

	if (!p)
		return false;
	while (*p) {
		while (isspace(*p))
			p++;
		if (!*p)
			break;
		for (end = p; *end && !isspace(*end); end++)
			;
		len = end - p;
		for (i = 0; i < ARRAY_SIZE(venus_id_tokens); i++) {
			keylen = strlen(venus_id_tokens[i].key);
			if (len < keylen || strncmp(p, venus_id_tokens[i].key, keylen))
				continue;
			if (len > keylen && p[keylen] != '=')
				continue;
			vallen = strlen(venus_id_tokens[i].value);
			if (seen[i] || len != keylen + 1 + vallen ||
			    p[keylen] != '=' ||
			    strncmp(p + keylen + 1, venus_id_tokens[i].value, vallen))
				return false;
			seen[i] = true;
		}
		p = end;
	}
	for (i = 0; i < ARRAY_SIZE(venus_id_tokens); i++)
		if (venus_id_tokens[i].required && !seen[i])
			return false;
	return true;
}

static bool __init venus_string_matches(const struct device_node *np,
				       const char *name, const char *value)
{
	const void *p;
	int len;

	p = of_get_property(np, name, &len);
	return p && len == strlen(value) + 1 && !memcmp(p, value, len);
}

static bool __init venus_cells_match(const struct device_node *np,
				    const char *name, const u32 *values,
				    size_t count)
{
	const __be32 *p;
	size_t i;
	int len;

	p = of_get_property(np, name, &len);
	if (!p || len != count * sizeof(*p))
		return false;
	for (i = 0; i < count; i++)
		if (be32_to_cpu(p[i]) != values[i])
			return false;
	return true;
}

static bool __init venus_board_matches(void)
{
	const u32 board[] = { 0x10008, 0 };

	return !IS_ENABLED(CONFIG_OF_DYNAMIC) && of_root &&
		of_machine_is_compatible("qcom,lahaina") &&
		venus_string_matches(of_root, "model",
			"Venus based on Qualcomm Technologies, Inc SM8350") &&
		venus_cells_match(of_root, "qcom,board-id", board, ARRAY_SIZE(board)) &&
		venus_cmdline_matches();
}

static bool __init venus_node_unpopulated(const struct device_node *np)
{
	return np && !of_node_check_flag(np, OF_POPULATED) &&
		!of_node_check_flag(np, OF_POPULATED_BUS);
}

static bool __init venus_subtree_unpopulated(struct device_node *np)
{
	struct device_node *child;

	if (!venus_node_unpopulated(np))
		return false;
	for_each_child_of_node(np, child) {
		if (!venus_subtree_unpopulated(child)) {
			of_node_put(child);
			return false;
		}
	}
	return true;
}

/* These objects and their name/value storage must outlive init memory. */
struct venus_status_property {
	struct property prop;
	char name[sizeof("status")];
	char value[sizeof("disabled")];
};

static int __init venus_disable_nodes(struct device_node **nodes, size_t count)
{
	struct venus_status_property *props;
	size_t i;

	for (i = 0; i < count; i++)
		if (!of_device_is_available(nodes[i]) ||
		    !venus_subtree_unpopulated(nodes[i]))
			return -EBUSY;
	props = kcalloc(count, sizeof(*props), GFP_KERNEL);
	if (!props)
		return -ENOMEM;
	for (i = 0; i < count; i++) {
		memcpy(props[i].name, "status", sizeof(props[i].name));
		memcpy(props[i].value, "disabled", sizeof(props[i].value));
		props[i].prop.name = props[i].name;
		props[i].prop.value = props[i].value;
		props[i].prop.length = sizeof(props[i].value);
	}
	/*
	 * All nodes and replacement names are valid before the first update.
	 * In this tree, of_update_property() can reject only a NULL name;
	 * __of_update_property() does not allocate and always returns zero.
	 * CONFIG_OF_DYNAMIC is excluded by the identity gate, so no reconfig
	 * notifier can run. Thus this preallocated commit cannot partially fail.
	 * OF retains any old property on deadprops; do not free it or props.
	 */
	for (i = 0; i < count; i++)
		of_update_property(nodes[i], &props[i].prop);
	return 0;
}

enum venus_pmr_node {
	VENUS_PMR_PARENT,
	VENUS_PMR_ZONE,
	VENUS_PMR_GND,
	VENUS_PMR_VREF,
	VENUS_PMR_TEMP,
	VENUS_PMR_DEBUG,
	VENUS_PMR_NODE_COUNT,
};

struct venus_pmr_spec {
	const char *path;
	const char *compatible;
	const char *label;
	u32 reg[2];
	u8 reg_count;
};

static const struct venus_pmr_spec venus_pmr_specs[] __initconst = {
	{ VENUS_PMR, "qcom,spmi-pmic", NULL, { 5, 0 }, 2 },
	{ "/soc/thermal-zones/pmr735b_tz", NULL, NULL, {}, 0 },
	{ VENUS_ADC "/pmr735b_ref_gnd", NULL, "pmr735b_ref_gnd", { 0x500 }, 1 },
	{ VENUS_ADC "/pmr735b_vref_1p25", NULL, "pmr735b_vref_1p25", { 0x501 }, 1 },
	{ VENUS_ADC "/pmr735b_die_temp", NULL, "pmr735b_die_temp", { 0x503 }, 1 },
	{ VENUS_DEBUG "/qcom,pmr735b-debug@5", "qcom,spmi-pmic", NULL, { 5, 0 }, 2 },
};

/* Reject unexpected consumers instead of leaving new dangling dependencies. */
static bool __init venus_pmr_references_match(struct device_node *temp,
		struct device_node *gpio, struct device_node *zone,
		struct device_node *adc)
{
	struct device_node *np;
	struct property *prop;
	const __be32 *cells;
	u32 value, channel;
	size_t i, count;
	bool allowed;

	if (!temp->phandle || !gpio->phandle || !adc->phandle)
		return false;
	for_each_of_allnodes(np) {
		for_each_property_of_node(np, prop) {
			if (!strcmp(prop->name, "phandle") ||
			    !strcmp(prop->name, "linux,phandle") ||
			    !prop->value || prop->length <= 0 ||
			    prop->length % sizeof(*cells))
				continue;
			cells = prop->value;
			count = prop->length / sizeof(*cells);
			for (i = 0; i < count; i++) {
				value = be32_to_cpu(cells[i]);
				allowed = np == zone && count == 1 &&
					!strcmp(prop->name, "thermal-sensors");
				if (value == gpio->phandle ||
				    (value == temp->phandle && !allowed))
					goto unexpected;
				if (strcmp(prop->name, "io-channels") ||
				    value != adc->phandle || i + 1 == count)
					continue;
				channel = be32_to_cpu(cells[i + 1]);
				if (channel != 0x500 && channel != 0x501 && channel != 0x503)
					continue;
				if (np != temp || count != 2 || i || channel != 0x503)
					goto unexpected;
			}
		}
	}
	return true;
unexpected:
	of_node_put(np);
	return false;
}

static int __init venus_pmr735b_fixup(void)
{
	struct device_node *nodes[VENUS_PMR_NODE_COUNT] = {};
	struct device_node *temp = NULL, *gpio = NULL, *adc, *spmi, *debug;
	const u32 zero[] = { 0 }, one[] = { 1 }, two[] = { 2 };
	const u32 pmk_reg[] = { 0, 0 }, adc_reg[] = { 0x3100 };
	const u32 temp_reg[] = { 0xa00 }, gpio_reg[] = { 0x8800 };
	const u32 temp_irq[] = { 5, 0xa, 0, 3 }, scaling[] = { 1, 1 };
	u32 thermal_link[1], adc_link[2];
	size_t i;
	int ret = -EINVAL;

	for (i = 0; i < ARRAY_SIZE(venus_pmr_specs); i++) {
		const struct venus_pmr_spec *spec = &venus_pmr_specs[i];

		nodes[i] = of_find_node_by_path(spec->path);
		if (!nodes[i] ||
		    (spec->compatible && !venus_string_matches(nodes[i],
						 "compatible", spec->compatible)) ||
		    (!spec->compatible && of_find_property(nodes[i], "compatible", NULL)) ||
		    (spec->label && !venus_string_matches(nodes[i], "label", spec->label)) ||
		    (spec->reg_count && !venus_cells_match(nodes[i], "reg",
						 spec->reg, spec->reg_count)))
			goto out;
	}
	temp = of_find_node_by_path(VENUS_PMR "/qcom,temp-alarm@a00");
	gpio = of_find_node_by_path(VENUS_PMR "/pinctrl@8800");
	adc = nodes[VENUS_PMR_GND]->parent;
	spmi = nodes[VENUS_PMR_PARENT]->parent;
	debug = nodes[VENUS_PMR_DEBUG]->parent;
	if (!temp || !gpio || !adc || !adc->parent || !spmi || !debug ||
	    temp->parent != nodes[VENUS_PMR_PARENT] ||
	    gpio->parent != nodes[VENUS_PMR_PARENT] ||
	    of_get_child_count(nodes[VENUS_PMR_PARENT]) != 2 ||
	    of_get_child_count(nodes[VENUS_PMR_DEBUG]) ||
	    nodes[VENUS_PMR_VREF]->parent != adc ||
	    nodes[VENUS_PMR_TEMP]->parent != adc || adc->parent->parent != spmi ||
	    !venus_node_unpopulated(spmi) || !venus_node_unpopulated(debug) ||
	    !venus_node_unpopulated(adc) || !venus_node_unpopulated(adc->parent) ||
	    !venus_string_matches(spmi, "compatible", "qcom,spmi-pmic-arb") ||
	    !venus_string_matches(debug, "compatible", "qcom,spmi-pmic-arb-debug") ||
	    !venus_string_matches(adc, "compatible", "qcom,spmi-adc7") ||
	    !venus_string_matches(adc->parent, "compatible", "qcom,spmi-pmic") ||
	    !venus_cells_match(adc->parent, "reg", pmk_reg, ARRAY_SIZE(pmk_reg)) ||
	    !venus_cells_match(adc, "reg", adc_reg, ARRAY_SIZE(adc_reg)) ||
	    !venus_cells_match(adc, "#io-channel-cells", one, 1) ||
	    !venus_cells_match(spmi, "qcom,ee", zero, 1) ||
	    !venus_string_matches(temp, "compatible", "qcom,spmi-temp-alarm") ||
	    !venus_string_matches(gpio, "compatible", "qcom,pmr735b-gpio") ||
	    !venus_cells_match(temp, "reg", temp_reg, 1) ||
	    !venus_cells_match(gpio, "reg", gpio_reg, 1) ||
	    !venus_cells_match(temp, "interrupts", temp_irq, ARRAY_SIZE(temp_irq)) ||
	    !venus_cells_match(temp, "#thermal-sensor-cells", zero, 1) ||
	    !venus_cells_match(gpio, "#gpio-cells", two, 1) ||
	    !venus_cells_match(gpio, "#interrupt-cells", two, 1) ||
	    !of_property_present(gpio, "gpio-controller") ||
	    !of_property_present(gpio, "interrupt-controller") ||
	    !of_property_present(nodes[VENUS_PMR_DEBUG], "qcom,can-sleep") ||
	    !venus_string_matches(temp, "io-channel-names", "thermal"))
		goto out;
	thermal_link[0] = temp->phandle;
	adc_link[0] = adc->phandle;
	adc_link[1] = 0x503;
	if (!venus_cells_match(nodes[VENUS_PMR_ZONE], "thermal-sensors", thermal_link, 1) ||
	    !venus_cells_match(temp, "io-channels", adc_link, 2) ||
	    !venus_pmr_references_match(temp, gpio, nodes[VENUS_PMR_ZONE], adc))
		goto out;
	for (i = VENUS_PMR_GND; i <= VENUS_PMR_TEMP; i++)
		if (of_get_child_count(nodes[i]) ||
		    !venus_cells_match(nodes[i], "qcom,pre-scaling", scaling, 2))
			goto out;
	ret = venus_disable_nodes(nodes, ARRAY_SIZE(nodes));
out:
	of_node_put(temp);
	of_node_put(gpio);
	for (i = 0; i < ARRAY_SIZE(nodes); i++)
		of_node_put(nodes[i]);
	return ret;
}


#define VENUS_I2C "/soc/i2c@a94000"
#define VENUS_J0 VENUS_I2C "/pm8008j@c"
#define VENUS_J1 VENUS_I2C "/pm8008j@d"
#define VENUS_J_CHIP VENUS_J0 "/pm8008-chip@900"
#define VENUS_J_REGS VENUS_J1 "/qcom,pm8008j-regulator"
#define VENUS_I0 VENUS_I2C "/pm8008i@8"
#define VENUS_I1 VENUS_I2C "/pm8008i@9"
#define VENUS_I_CHIP VENUS_I0 "/pm8008-chip@900"
#define VENUS_I_REGS VENUS_I1 "/qcom,pm8008i-regulator"
#define VENUS_PINCTRL "/soc/pinctrl@f000000"
#define VENUS_RSC "/soc/rsc@18200000"
#define VENUS_S12 VENUS_RSC "/rpmh-regulator-smpb12/regulator-pm8350-s12"
#define VENUS_S1 VENUS_RSC "/rpmh-regulator-smpc1/regulator-pm8350c-s1"
#define VENUS_BOB VENUS_RSC "/rpmh-regulator-bobc1/regulator-pm8350c-bob"

enum venus_j_node {
	VENUS_J_PRIMARY,
	VENUS_J_SECONDARY,
	VENUS_J_CHIP_NODE,
	VENUS_J_ENABLE,
	VENUS_J_REVID,
	VENUS_J_REGULATORS,
	VENUS_J_L1,
	VENUS_J_L2,
	VENUS_J_L3,
	VENUS_J_L4,
	VENUS_J_L5,
	VENUS_J_L6,
	VENUS_J_L7,
	VENUS_J_NODE_COUNT,
};

struct venus_j_spec {
	const char *path;
	const char *compatible;
	const char *regulator_name;
	int parent;
	u32 reg;
	u8 children;
	bool has_reg;
	bool address_cells;
};

static const struct venus_j_spec venus_j_specs[] __initconst = {
	{ VENUS_J0, "qcom,i2c-pmic", NULL, -1, 0xc, 2, true, true },
	{ VENUS_J1, "qcom,i2c-pmic", NULL, -1, 0xd, 1, true, true },
	{ VENUS_J_CHIP, "qcom,pm8008-chip", NULL,
	  VENUS_J_PRIMARY, 0x900, 1, true, false },
	{ VENUS_J_CHIP "/qcom,pm8008-chip-en", NULL, "pm8008j-chip-en",
	  VENUS_J_CHIP_NODE, 0, 0, false, false },
	{ VENUS_J0 "/qcom,revid@100", "qcom,qpnp-revid", NULL,
	  VENUS_J_PRIMARY, 0x100, 0, true, false },
	{ VENUS_J_REGS, "qcom,pm8008-regulator", NULL,
	  VENUS_J_SECONDARY, 0, 7, false, true },
	{ VENUS_J_REGS "/regulator@4000", NULL, "pm8008j_l1",
	  VENUS_J_REGULATORS, 0x4000, 0, true, false },
	{ VENUS_J_REGS "/regulator@4100", NULL, "pm8008j_l2",
	  VENUS_J_REGULATORS, 0x4100, 0, true, false },
	{ VENUS_J_REGS "/regulator@4200", NULL, "pm8008j_l3",
	  VENUS_J_REGULATORS, 0x4200, 0, true, false },
	{ VENUS_J_REGS "/regulator@4300", NULL, "pm8008j_l4",
	  VENUS_J_REGULATORS, 0x4300, 0, true, false },
	{ VENUS_J_REGS "/regulator@4400", NULL, "pm8008j_l5",
	  VENUS_J_REGULATORS, 0x4400, 0, true, false },
	{ VENUS_J_REGS "/regulator@4500", NULL, "pm8008j_l6",
	  VENUS_J_REGULATORS, 0x4500, 0, true, false },
	{ VENUS_J_REGS "/regulator@4600", NULL, "pm8008j_l7",
	  VENUS_J_REGULATORS, 0x4600, 0, true, false },
};

static bool __init venus_phandle_matches(struct device_node *np,
					const char *name, const char *path)
{
	struct device_node *supplier = of_find_node_by_path(path);
	bool matches = false;

	if (supplier && supplier->phandle && of_device_is_available(supplier))
		matches = venus_cells_match(np, name, &supplier->phandle, 1);
	of_node_put(supplier);
	return matches;
}

static bool __init venus_boolean_matches(struct device_node *np,
					const char *name)
{
	struct property *prop = of_find_property(np, name, NULL);

	return prop && !prop->length;
}

/* Check the pin description without selecting it or touching the GPIO. */
static bool __init venus_pm8008_pin_matches(struct device_node *np,
				const char *path, const char *pin_name)
{
	struct device_node *pin = of_find_node_by_path(path);
	struct device_node *mux = NULL, *config = NULL;
	const u32 drive[] = { 2 };
	bool matches = false;

	if (!pin)
		return false;
	mux = of_get_child_by_name(pin, "mux");
	config = of_get_child_by_name(pin, "config");
	if (!mux || !config || of_get_child_count(pin) != 2 ||
	    of_get_child_count(mux) || of_get_child_count(config) ||
	    !venus_string_matches(np, "pinctrl-names", "default") ||
	    !venus_phandle_matches(np, "pinctrl-0", path) ||
	    !venus_string_matches(mux, "pins", pin_name) ||
	    !venus_string_matches(mux, "function", "gpio") ||
	    !venus_string_matches(config, "pins", pin_name) ||
	    !venus_cells_match(config, "drive-strength", drive, 1) ||
	    !venus_boolean_matches(config, "bias-disable") ||
	    !venus_boolean_matches(config, "output-high") ||
	    of_property_present(config, "output-low"))
		goto out;
	matches = true;
out:
	of_node_put(config);
	of_node_put(mux);
	of_node_put(pin);
	return matches;
}

static bool __init venus_pm8008_supplies_match(struct device_node *np, bool j)
{
	return venus_phandle_matches(np, "pm8008_en-supply",
			j ? VENUS_J_CHIP "/qcom,pm8008-chip-en" :
			    VENUS_I_CHIP "/qcom,pm8008-chip-en") &&
		venus_phandle_matches(np, "vdd_l1_l2-supply", VENUS_S12) &&
		venus_phandle_matches(np, "vdd_l3_l4-supply",
					j ? VENUS_S1 : VENUS_BOB) &&
		venus_phandle_matches(np, "vdd_l5-supply",
					j ? VENUS_BOB : VENUS_S1) &&
		venus_phandle_matches(np, "vdd_l6-supply", VENUS_BOB) &&
		venus_phandle_matches(np, "vdd_l7-supply", VENUS_BOB);
}

/* The populated U7306 must retain the I address, reset and input topology. */
static bool __init venus_pm8008i_matches(struct device_node *bus)
{
	struct device_node *primary = of_find_node_by_path(VENUS_I0);
	struct device_node *secondary = of_find_node_by_path(VENUS_I1);
	struct device_node *regs = of_find_node_by_path(VENUS_I_REGS);
	const u32 primary_reg[] = { 8 }, secondary_reg[] = { 9 };
	bool matches = false;

	if (!primary || !secondary || !regs ||
	    primary->parent != bus || secondary->parent != bus ||
	    regs->parent != secondary ||
	    !of_device_is_available(primary) || !of_device_is_available(secondary) ||
	    !of_device_is_available(regs) ||
	    !venus_subtree_unpopulated(primary) ||
	    !venus_subtree_unpopulated(secondary) ||
	    !venus_string_matches(primary, "compatible", "qcom,i2c-pmic") ||
	    !venus_string_matches(secondary, "compatible", "qcom,i2c-pmic") ||
	    !venus_string_matches(regs, "compatible", "qcom,pm8008-regulator") ||
	    !venus_cells_match(primary, "reg", primary_reg, 1) ||
	    !venus_cells_match(secondary, "reg", secondary_reg, 1) ||
	    !venus_pm8008_pin_matches(primary,
			VENUS_PINCTRL "/pm8008i_active", "gpio33") ||
	    !venus_pm8008_supplies_match(regs, false))
		goto out;
	matches = true;
out:
	of_node_put(regs);
	of_node_put(secondary);
	of_node_put(primary);
	return matches;
}

/*
 * This known numeric bandwidth property has three 1600 values, equal to the
 * captured J L7 phandle by coincidence. It contains AB/IB pairs, not handles.
 * Do not suppress unknown collisions in other properties.
 */
static bool __init venus_j_bandwidth_numbers(struct device_node *np,
					    struct property *prop)
{
	const u32 paths[] = { 2 }, cases[] = { 8 };
	struct device_node *sdhci;
	bool matches;

	if (strcmp(prop->name, "qcom,msm-bus,vectors-KBps") ||
	    prop->length != 8 * 2 * 2 * sizeof(__be32) ||
	    !venus_string_matches(np, "compatible", "qcom,sdhci-msm-v5") ||
	    !venus_cells_match(np, "qcom,msm-bus,num-paths", paths, 1) ||
	    !venus_cells_match(np, "qcom,msm-bus,num-cases", cases, 1))
		return false;

	/* full_name may contain only the local node name after unflattening. */
	sdhci = of_find_node_by_path("/soc/sdhci@8804000");
	matches = sdhci && np == sdhci;
	of_node_put(sdhci);
	return matches;
}

static bool __init venus_pm8008j_references_match(struct device_node **nodes)
{
	struct device_node *np;
	struct property *prop;
	const __be32 *cells;
	size_t i, j, k, count;
	u32 value;

	for (j = VENUS_J_ENABLE; j < VENUS_J_NODE_COUNT; j++)
		if (j != VENUS_J_REVID && !nodes[j]->phandle)
			return false;
	for (j = 0; j < VENUS_J_NODE_COUNT; j++)
		for (k = 0; k < j; k++)
			if (nodes[j]->phandle &&
			    nodes[j]->phandle == nodes[k]->phandle)
				return false;
	for_each_of_allnodes(np) {
		for_each_property_of_node(np, prop) {
			if (!strcmp(prop->name, "phandle") ||
			    !strcmp(prop->name, "linux,phandle") ||
			    !prop->value || prop->length <= 0 ||
			    prop->length % sizeof(*cells) ||
			    venus_j_bandwidth_numbers(np, prop))
				continue;
			cells = prop->value;
			count = prop->length / sizeof(*cells);
			for (i = 0; i < count; i++) {
				value = be32_to_cpu(cells[i]);
				for (j = 0; j < VENUS_J_NODE_COUNT; j++) {
					if (!nodes[j]->phandle ||
					    value != nodes[j]->phandle)
						continue;
					if (np == nodes[VENUS_J_REGULATORS] &&
					    j == VENUS_J_ENABLE && count == 1 &&
					    !strcmp(prop->name, "pm8008_en-supply"))
						continue;
					of_node_put(np);
					return false;
				}
			}
		}
	}
	return true;
}

static int __init venus_pm8008j_fixup(void)
{
	struct device_node *nodes[VENUS_J_NODE_COUNT] = {};
	struct device_node *bus = of_find_node_by_path(VENUS_I2C);
	const u32 bus_reg[] = { 0xa94000, 0x4000 };
	const u32 one[] = { 1 }, zero[] = { 0 };
	size_t i;
	int ret = -EINVAL;

	if (!bus || !of_device_is_available(bus) ||
	    !venus_node_unpopulated(bus) ||
	    !venus_string_matches(bus, "compatible", "qcom,i2c-geni") ||
	    !venus_cells_match(bus, "reg", bus_reg, ARRAY_SIZE(bus_reg)) ||
	    !venus_cells_match(bus, "#address-cells", one, 1) ||
	    !venus_cells_match(bus, "#size-cells", zero, 1))
		goto out;
	for (i = 0; i < ARRAY_SIZE(venus_j_specs); i++) {
		const struct venus_j_spec *spec = &venus_j_specs[i];

		nodes[i] = of_find_node_by_path(spec->path);
		if (!nodes[i] || !of_device_is_available(nodes[i]) ||
		    nodes[i]->parent != (spec->parent < 0 ? bus : nodes[spec->parent]) ||
		    of_get_child_count(nodes[i]) != spec->children ||
		    (spec->compatible && !venus_string_matches(nodes[i],
					"compatible", spec->compatible)) ||
		    (!spec->compatible && of_property_present(nodes[i], "compatible")) ||
		    (spec->regulator_name && !venus_string_matches(nodes[i],
					"regulator-name", spec->regulator_name)) ||
		    (spec->has_reg && !venus_cells_match(nodes[i], "reg", &spec->reg, 1)) ||
		    (!spec->has_reg && of_property_present(nodes[i], "reg")) ||
		    (spec->address_cells &&
		     (!venus_cells_match(nodes[i], "#address-cells", one, 1) ||
		      !venus_cells_match(nodes[i], "#size-cells", zero, 1))))
			goto out;
	}
	if (!venus_pm8008_pin_matches(nodes[VENUS_J_PRIMARY],
			VENUS_PINCTRL "/pm8008j_active", "gpio35") ||
	    !venus_pm8008_supplies_match(nodes[VENUS_J_REGULATORS], true) ||
	    !venus_pm8008i_matches(bus) ||
	    !venus_pm8008j_references_match(nodes))
		goto out;
	/* Both bank parents, with every descendant checked before publication. */
	ret = venus_disable_nodes(nodes, 2);
out:
	for (i = 0; i < ARRAY_SIZE(nodes); i++)
		of_node_put(nodes[i]);
	of_node_put(bus);
	return ret;
}

#define VENUS_TM VENUS_SPMI "/qcom,pmk8350@0/adc_tm@3400"
#define VENUS_CAM_ZONE "/soc/thermal-zones/cam_therm1"

static const u32 venus_tm_channels[] __initconst = {
	0x144, 0x347, 0x146, 0x147, 0x44b, 0x34b, 0x34a, 0x44,
};

/*
 * K2 CN MP0 schematic RT4203 is NM. Independent Mi 11 board photographs
 * show the corresponding empty pads. This is not a conversion workaround.
 */
struct venus_cam_properties {
	struct venus_status_property status[3];
	struct property io;
	char io_name[sizeof("io-channels")];
	__be32 channels[(ARRAY_SIZE(venus_tm_channels) - 1) * 2];
};

static bool __init venus_cam_references_match(struct device_node *adc,
		struct device_node *tm, struct device_node *zone)
{
	struct device_node *np;
	struct property *prop;
	const __be32 *cells;
	size_t i, count;
	u32 phandle;

	for_each_of_allnodes(np) {
		for_each_property_of_node(np, prop) {
			if (!prop->value || prop->length < 2 * (int)sizeof(*cells) ||
			    prop->length % sizeof(*cells))
				continue;
			cells = prop->value;
			count = prop->length / sizeof(*cells);
			for (i = 0; i + 1 < count; i++) {
				if (be32_to_cpu(cells[i + 1]) != 0x146)
					continue;
				phandle = be32_to_cpu(cells[i]);
				if (phandle == adc->phandle &&
				    (np != tm || strcmp(prop->name, "io-channels") ||
				     count != ARRAY_SIZE(venus_tm_channels) * 2 ||
				     i != 4))
					goto unexpected;
				if (phandle == tm->phandle &&
				    (np != zone || strcmp(prop->name, "thermal-sensors") ||
				     count != 2 || i))
					goto unexpected;
			}
		}
	}
	return true;
unexpected:
	of_node_put(np);
	return false;
}

static int __init venus_cam_therm_fixup(void)
{
	struct device_node *adc = NULL, *tm = NULL, *child;
	struct device_node *nodes[3] = {};
	struct device_node *trips = NULL, *trip = NULL;
	struct venus_cam_properties *props;
	const __be32 *io;
	const u32 one[] = { 1 }, zero[] = { 0 }, pmk_reg[] = { 0, 0 };
	const u32 adc_reg[] = { 0x3100 }, tm_reg[] = { 0x3400 };
	const u32 channel[] = { 0x146 }, scaling[] = { 1, 1 };
	const u32 settle[] = { 200 }, temperature[] = { 125000 };
	const u32 hysteresis[] = { 1000 };
	u32 io_links[ARRAY_SIZE(venus_tm_channels) * 2], thermal_link[2];
	size_t i, j;
	int len, ret = -EINVAL;

	adc = of_find_node_by_path(VENUS_ADC);
	tm = of_find_node_by_path(VENUS_TM);
	nodes[0] = of_find_node_by_path(VENUS_ADC "/pm8350_hot_pocket_therm");
	nodes[1] = of_find_node_by_path(VENUS_TM "/pm8350_hot_pocket_therm");
	nodes[2] = of_find_node_by_path(VENUS_CAM_ZONE);
	trips = of_find_node_by_path(VENUS_CAM_ZONE "/trips");
	trip = of_find_node_by_path(VENUS_CAM_ZONE "/trips/active-config0");
	if (!adc || !tm || !adc->parent || !adc->parent->parent ||
	    tm->parent != adc->parent || !adc->phandle || !tm->phandle ||
	    !venus_subtree_unpopulated(adc) || !venus_subtree_unpopulated(tm) ||
	    !venus_node_unpopulated(adc->parent) ||
	    !venus_node_unpopulated(adc->parent->parent) ||
	    !of_device_is_available(adc) || !of_device_is_available(tm) ||
	    !of_device_is_available(adc->parent) ||
	    !of_device_is_available(adc->parent->parent) ||
	    !venus_string_matches(adc->parent->parent, "compatible",
				  "qcom,spmi-pmic-arb") ||
	    !venus_string_matches(adc->parent, "compatible", "qcom,spmi-pmic") ||
	    !venus_cells_match(adc->parent, "reg", pmk_reg, ARRAY_SIZE(pmk_reg)) ||
	    !venus_string_matches(adc, "compatible", "qcom,spmi-adc7") ||
	    !venus_cells_match(adc, "reg", adc_reg, 1) ||
	    !venus_cells_match(adc, "#io-channel-cells", one, 1) ||
	    !venus_string_matches(tm, "compatible", "qcom,adc-tm7") ||
	    !venus_cells_match(tm, "reg", tm_reg, 1) ||
	    !venus_cells_match(tm, "#thermal-sensor-cells", one, 1) ||
	    of_find_property(tm, "io-channel-names", NULL) ||
	    of_get_child_count(tm) != ARRAY_SIZE(venus_tm_channels))
		goto out;
	for (i = 0; i < ARRAY_SIZE(nodes); i++)
		if (!nodes[i] || !of_device_is_available(nodes[i]) ||
		    !venus_subtree_unpopulated(nodes[i]) ||
		    of_find_property(nodes[i], "status", NULL) ||
		    of_find_property(nodes[i], "compatible", NULL))
			goto out;
	if (nodes[0]->parent != adc || nodes[1]->parent != tm ||
	    of_get_child_count(nodes[0]) || of_get_child_count(nodes[1]) ||
	    !venus_cells_match(nodes[0], "reg", channel, 1) ||
	    !venus_cells_match(nodes[1], "reg", channel, 1) ||
	    !venus_string_matches(nodes[0], "label", "pm8350_hot_pocket_therm") ||
	    !venus_cells_match(nodes[0], "qcom,pre-scaling", scaling, 2) ||
	    !venus_cells_match(nodes[0], "qcom,hw-settle-time", settle, 1) ||
	    !venus_cells_match(nodes[1], "qcom,hw-settle-time", settle, 1) ||
	    !of_property_present(nodes[0], "qcom,ratiometric") ||
	    !of_property_present(nodes[1], "qcom,ratiometric") ||
	    of_property_present(nodes[1], "qcom,kernel-client") ||
	    !venus_cells_match(nodes[2], "polling-delay", zero, 1) ||
	    !venus_cells_match(nodes[2], "polling-delay-passive", zero, 1) ||
	    !venus_string_matches(nodes[2], "thermal-governor", "user_space") ||
	    !of_property_present(nodes[2], "wake-capable-sensor") ||
	    !trips || !trip || trips->parent != nodes[2] || trip->parent != trips ||
	    of_get_child_count(nodes[2]) != 1 || of_get_child_count(trips) != 1 ||
	    !venus_cells_match(trip, "temperature", temperature, 1) ||
	    !venus_cells_match(trip, "hysteresis", hysteresis, 1) ||
	    !venus_string_matches(trip, "type", "passive"))
		goto out;

	i = 0;
	for_each_available_child_of_node(tm, child) {
		if (i >= ARRAY_SIZE(venus_tm_channels) ||
		    !venus_cells_match(child, "reg", &venus_tm_channels[i], 1)) {
			of_node_put(child);
			goto out;
		}
		i++;
	}
	if (i != ARRAY_SIZE(venus_tm_channels))
		goto out;
	for (i = 0; i < ARRAY_SIZE(venus_tm_channels); i++) {
		io_links[2 * i] = adc->phandle;
		io_links[2 * i + 1] = venus_tm_channels[i];
	}
	thermal_link[0] = tm->phandle;
	thermal_link[1] = 0x146;
	if (!venus_cells_match(tm, "io-channels", io_links, ARRAY_SIZE(io_links)) ||
	    !venus_cells_match(nodes[2], "thermal-sensors", thermal_link, 2) ||
	    !venus_cam_references_match(adc, tm, nodes[2]))
		goto out;
	io = of_get_property(tm, "io-channels", &len);
	if (!io || len != sizeof(io_links))
		goto out;

	/* Prepare every replacement before changing the first live property. */
	props = kzalloc(sizeof(*props), GFP_KERNEL);
	if (!props) {
		ret = -ENOMEM;
		goto out;
	}
	for (i = 0; i < ARRAY_SIZE(nodes); i++) {
		memcpy(props->status[i].name, "status", sizeof(props->status[i].name));
		memcpy(props->status[i].value, "disabled", sizeof(props->status[i].value));
		props->status[i].prop.name = props->status[i].name;
		props->status[i].prop.value = props->status[i].value;
		props->status[i].prop.length = sizeof(props->status[i].value);
	}
	for (i = 0, j = 0; i < ARRAY_SIZE(venus_tm_channels); i++) {
		if (venus_tm_channels[i] == 0x146)
			continue;
		memcpy(&props->channels[j], &io[2 * i], 2 * sizeof(*io));
		j += 2;
	}
	memcpy(props->io_name, "io-channels", sizeof(props->io_name));
	props->io.name = props->io_name;
	props->io.value = props->channels;
	props->io.length = sizeof(props->channels);
	/*
	 * Like venus_disable_nodes(), the complete preallocated commit has no
	 * failing update path in this tree. The shared identity gate excludes
	 * CONFIG_OF_DYNAMIC; ordinary arch_initcall precedes OF population.
	 * All names and values live in this retained allocation, not init data.
	 */
	of_update_property(tm, &props->io);
	for (i = 0; i < ARRAY_SIZE(nodes); i++)
		of_update_property(nodes[i], &props->status[i].prop);
	ret = 0;
out:
	of_node_put(trip);
	of_node_put(trips);
	for (i = 0; i < ARRAY_SIZE(nodes); i++)
		of_node_put(nodes[i]);
	of_node_put(tm);
	of_node_put(adc);
	return ret;
}

/*
 * MiCode venus-sm8350.dtsi disables PCIe1, but its common include leaves
 * wil6210 enabled. K2 CN MP0 routes WCN6851 through PCIe0; PCIe1 is open
 * and the 11ad schematic sheet is unpopulated. Match that inherited pair
 * before removing its impossible S1C consumer. Do not touch the supply.
 */
static int __init venus_wil6210_fixup(void)
{
	struct device_node *wil, *pcie, *supply, *np;
	struct property *prop;
	const __be32 *cells;
	const u32 one[] = { 1 };
	size_t i, count;
	int ret = -EINVAL;

	wil = of_find_node_by_path("/soc/qcom,wil6210");
	pcie = of_find_node_by_path("/soc/qcom,pcie@1c08000");
	supply = of_find_node_by_path(VENUS_S1);
	if (!wil || !pcie || !supply || !wil->phandle ||
	    !pcie->phandle || !supply->phandle ||
	    !venus_string_matches(wil, "compatible", "qcom,wil6210") ||
	    !venus_string_matches(wil, "status", "ok") ||
	    of_get_child_count(wil) ||
	    !venus_string_matches(pcie, "compatible", "qcom,pci-msm") ||
	    !venus_string_matches(pcie, "status", "disabled") ||
	    !venus_node_unpopulated(pcie) ||
	    !venus_cells_match(pcie, "cell-index", one, 1) ||
	    !venus_cells_match(pcie, "linux,pci-domain", one, 1) ||
	    !venus_cells_match(wil, "qcom,pcie-parent", &pcie->phandle, 1) ||
	    !of_device_is_available(supply) ||
	    !venus_string_matches(supply, "regulator-name", "pm8350c_s1") ||
	    !venus_cells_match(wil, "vdd-s1c-supply", &supply->phandle, 1))
		goto out;

	/* Fail closed if a future tree adds a consumer of this leaf. */
	for_each_of_allnodes(np) {
		for_each_property_of_node(np, prop) {
			if (!strcmp(prop->name, "phandle") ||
			    !strcmp(prop->name, "linux,phandle") ||
			    !prop->value || prop->length <= 0 ||
			    prop->length % sizeof(*cells))
				continue;
			cells = prop->value;
			count = prop->length / sizeof(*cells);
			for (i = 0; i < count; i++) {
				if (be32_to_cpu(cells[i]) == wil->phandle) {
					of_node_put(np);
					goto out;
				}
			}
		}
	}
	ret = venus_disable_nodes(&wil, 1);
out:
	of_node_put(supply);
	of_node_put(pcie);
	of_node_put(wil);
	return ret;
}

static int __init venus_board_init(void)
{
	int ret, j_ret, cam_ret, wil_ret;

	if (!venus_board_matches()) {
		pr_info("venus-board: CN MP identity gate not matched; DT unchanged\n");
		return 0;
	}
	/* K2 CN MP0 schematic: only PMR735A (U1800); SID5 is not populated. */
	ret = venus_pmr735b_fixup();
	if (ret)
		pr_err("venus-board: PMR735B correction not applied; PMR735B properties unchanged (%d)\n", ret);
	else
		pr_info("venus-board: CN MP PMR735B population corrected (6 nodes)\n");
	/* K2 CN MP0 has U7306 at I; the inherited J instance is not populated. */
	j_ret = venus_pm8008j_fixup();
	if (j_ret)
		pr_err("venus-board: PM8008J correction not applied; PM8008J properties unchanged (%d)\n",
		       j_ret);
	else
		pr_info("venus-board: CN MP PM8008J population corrected (2 banks)\n");
	cam_ret = venus_cam_therm_fixup();
	if (cam_ret)
		pr_err("venus-board: CAM_THERM correction not applied; CAM_THERM properties unchanged (%d)\n",
		       cam_ret);
	else
		pr_info("venus-board: CN MP unpopulated CAM_THERM corrected (3 nodes, 1 IIO link)\n");
	wil_ret = venus_wil6210_fixup();
	if (wil_ret)
		pr_err("venus-board: WiGig correction not applied; wil6210 properties unchanged (%d)\n",
		       wil_ret);
	else
		pr_info("venus-board: CN MP unpopulated WiGig corrected (1 node)\n");
	return ret ? ret : (j_ret ? j_ret : (cam_ret ? cam_ret : wil_ret));
}
/* The default OF platform population is arch_initcall_sync, after this. */
arch_initcall(venus_board_init);
