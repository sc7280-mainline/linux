// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2026, Luca Weiss <luca.weiss@fairphone.com>
 */

#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regulator/consumer.h>

#include <drm/drm_atomic_state_helper.h>
#include <drm/drm_bridge.h>
#include <drm/drm_of.h>

struct px8618_bridge {
	struct drm_bridge bridge;
	struct drm_bridge *next_bridge;
	struct device *dev;
	struct gpio_desc *reset_gpio;
	struct gpio_desc *wakeup_gpio; /* For 1-wire GPIO control */
	struct gpio_desc *ready_gpio;
	struct regulator *vdd;
	struct clk *xin_clk;
};

static struct px8618_bridge *bridge_to_px8618_bridge(struct drm_bridge *bridge)
{
	return container_of(bridge, struct px8618_bridge, bridge);
}

static int px8618_bridge_attach(struct drm_bridge *bridge,
				struct drm_encoder *encoder,
				enum drm_bridge_attach_flags flags)
{
	struct px8618_bridge *px = bridge_to_px8618_bridge(bridge);

	if (!(flags & DRM_BRIDGE_ATTACH_NO_CONNECTOR))
		return -EINVAL;

	return drm_bridge_attach(encoder, px->next_bridge, bridge,
				 DRM_BRIDGE_ATTACH_NO_CONNECTOR);
}

static void px8618_bridge_atomic_pre_enable(struct drm_bridge *bridge,
					    struct drm_atomic_commit *state)
{
	struct px8618_bridge *px = bridge_to_px8618_bridge(bridge);
	int ready_asserted;
	int ret;

	ret = regulator_enable(px->vdd);
	if (ret)
		dev_err(px->dev, "Failed to enable regulator: %d\n", ret);

	ret = clk_prepare_enable(px->xin_clk);
	if (ret)
		dev_err(px->dev, "Failed to enable xin clk: %d\n", ret);

	fsleep(3000);

	ret = gpiod_direction_output(px->reset_gpio, 0);
	if (ret)
		dev_err(px->dev, "Failed to de-assert reset GPIO: %d\n", ret);

	ret = readx_poll_timeout(gpiod_get_value_cansleep,
				 px->ready_gpio, ready_asserted,
				 ready_asserted > 0, 500, 20000);
	if (ret)
		dev_err(px->dev, "Waiting for ready_gpio assertion failed: %d\n", ret);
}

static void px8618_bridge_atomic_post_disable(struct drm_bridge *bridge,
					      struct drm_atomic_commit *state)
{
	struct px8618_bridge *px = bridge_to_px8618_bridge(bridge);
	int ret;

	ret = gpiod_set_value_cansleep(px->reset_gpio, 1);
	if (ret)
		dev_err(px->dev, "Failed to assert reset GPIO: %d\n", ret);

	clk_disable_unprepare(px->xin_clk);

	ret = regulator_disable(px->vdd);
	if (ret)
		dev_err(px->dev, "Failed to disable regulator: %d\n", ret);
}

static const struct drm_bridge_funcs px8618_bridge_funcs = {
	.attach = px8618_bridge_attach,
	.atomic_pre_enable = px8618_bridge_atomic_pre_enable,
	.atomic_post_disable = px8618_bridge_atomic_post_disable,
	.atomic_duplicate_state = drm_atomic_helper_bridge_duplicate_state,
	.atomic_destroy_state = drm_atomic_helper_bridge_destroy_state,
	.atomic_reset = drm_atomic_helper_bridge_reset,
};

static int px8618_bridge_probe(struct i2c_client *i2c)
{
	struct device *dev = &i2c->dev;
	struct px8618_bridge *px;

	px = devm_drm_bridge_alloc(dev, struct px8618_bridge, bridge, &px8618_bridge_funcs);
	if (IS_ERR(px))
		return PTR_ERR(px);

	px->dev = dev;

	px->xin_clk = devm_clk_get(dev, NULL);
	if (IS_ERR(px->xin_clk))
		return dev_err_probe(dev, PTR_ERR(px->xin_clk), "Failed to get xin clock\n");

	/* Don't disturb the reset, keep the continuous splash from the bootloader intact. */
	px->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_ASIS);
	if (IS_ERR(px->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(px->reset_gpio), "Failed to get reset GPIO\n");

	px->wakeup_gpio = devm_gpiod_get(dev, "wakeup", GPIOD_OUT_LOW);
	if (IS_ERR(px->wakeup_gpio))
		return dev_err_probe(dev, PTR_ERR(px->wakeup_gpio), "Failed to get wakeup GPIO\n");

	px->ready_gpio = devm_gpiod_get(dev, "ready", GPIOD_IN);
	if (IS_ERR(px->ready_gpio))
		return dev_err_probe(dev, PTR_ERR(px->ready_gpio), "Failed to get ready GPIO\n");

	px->vdd = devm_regulator_get(dev, "vdd");
	if (IS_ERR(px->vdd))
		return dev_err_probe(dev, PTR_ERR(px->vdd), "Failed to get vdd regulator\n");

	px->next_bridge = devm_drm_of_get_bridge(dev, dev->of_node, 1, 0);
	if (IS_ERR(px->next_bridge))
		return dev_err_probe(dev, PTR_ERR(px->next_bridge),
				     "Failed to acquire drm_bridge\n");

	px->bridge.of_node = dev->of_node;
	px->bridge.pre_enable_prev_first = true;

	return devm_drm_bridge_add(dev, &px->bridge);
}

static const struct of_device_id px8618_bridge_of_ids[] = {
	{ .compatible = "pixelworks,px8618" },
	{ /* sentinel */ }
};

MODULE_DEVICE_TABLE(of, px8618_bridge_of_ids);

static struct i2c_driver px8618_bridge_driver = {
	.driver = {
		.name = "pixelworks-px8618",
		.of_match_table = px8618_bridge_of_ids,
	},
	.probe = px8618_bridge_probe,
};
module_i2c_driver(px8618_bridge_driver);

MODULE_AUTHOR("Luca Weiss <luca.weiss@fairphone.com>");
MODULE_DESCRIPTION("Pixelworks PX8618 bridge driver");
MODULE_LICENSE("GPL");
