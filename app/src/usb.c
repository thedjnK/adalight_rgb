/*
 * Copyright (c) 2023 Nordic Semiconductor ASA.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/usb/usbd.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(usb, CONFIG_ADALIGHT_RGB_LOG_LEVEL);

static struct usbd_context usb_context;

static const char *const blocklist[] = {
	NULL,
};

/*
 * Instantiate a context named usb_context using the default USB device
 * controller, the Zephyr project vendor ID, and the sample product ID.
 * Zephyr project vendor ID must not be used outside of Zephyr samples.
 */
USBD_DEVICE_DEFINE(usb_context,
		   DEVICE_DT_GET(DT_ALIAS(usb_cdc)),
		   CONFIG_SAMPLE_USBD_VID, CONFIG_SAMPLE_USBD_PID);

USBD_DESC_LANG_DEFINE(sample_lang);
USBD_DESC_MANUFACTURER_DEFINE(sample_mfr, CONFIG_SAMPLE_USBD_MANUFACTURER);
USBD_DESC_PRODUCT_DEFINE(sample_product, CONFIG_SAMPLE_USBD_PRODUCT);
IF_ENABLED(CONFIG_HWINFO, (USBD_DESC_SERIAL_NUMBER_DEFINE(sample_sn)));

USBD_DESC_CONFIG_DEFINE(fs_cfg_desc, "FS Configuration");

static const uint8_t attributes = (IS_ENABLED(CONFIG_SAMPLE_USBD_SELF_POWERED) ?
				   USB_SCD_SELF_POWERED : 0) |
				  (IS_ENABLED(CONFIG_SAMPLE_USBD_REMOTE_WAKEUP) ?
				   USB_SCD_REMOTE_WAKEUP : 0);

/* Full speed configuration */
USBD_CONFIGURATION_DEFINE(sample_fs_config,
			  attributes,
			  CONFIG_SAMPLE_USBD_MAX_POWER, &fs_cfg_desc);

#if CONFIG_SAMPLE_USBD_20_EXTENSION_DESC
/*
 * This does not yet provide valuable information, but rather serves as an
 * example, and will be improved in the future.
 */
static const struct usb_bos_capability_lpm bos_cap_lpm = {
	.bLength = sizeof(struct usb_bos_capability_lpm),
	.bDescriptorType = USB_DESC_DEVICE_CAPABILITY,
	.bDevCapabilityType = USB_BOS_CAPABILITY_EXTENSION,
	.bmAttributes = 0UL,
};

USBD_DESC_BOS_DEFINE(sample_usbext, sizeof(bos_cap_lpm), &bos_cap_lpm);
#endif

static void sample_msg_cb(struct usbd_context *const ctx, const struct usbd_msg *msg);

int usb_device_setup(void)
{
	int err;

	err = usbd_add_descriptor(&usb_context, &sample_lang);

	if (err != 0) {
		LOG_ERR("Failed to initialize language descriptor (%d)", err);
		return err;
	}

	err = usbd_add_descriptor(&usb_context, &sample_mfr);

	if (err != 0) {
		LOG_ERR("Failed to initialize manufacturer descriptor (%d)", err);
		return err;
	}

	err = usbd_add_descriptor(&usb_context, &sample_product);

	if (err != 0) {
		LOG_ERR("Failed to initialize product descriptor (%d)", err);
		return err;
	}

	IF_ENABLED(CONFIG_HWINFO, (
		err = usbd_add_descriptor(&usb_context, &sample_sn);
	))

	if (err != 0) {
		LOG_ERR("Failed to initialize SN descriptor (%d)", err);
		return err;
	}

	err = usbd_add_configuration(&usb_context, USBD_SPEED_FS,
				     &sample_fs_config);
	if (err != 0) {
		LOG_ERR("Failed to add Full-Speed configuration");
		return err;
	}

	err = usbd_register_all_classes(&usb_context, USBD_SPEED_FS, 1, blocklist);

	if (err != 0) {
		LOG_ERR("Failed to add register classes");
		return err;
	}

	usbd_self_powered(&usb_context, attributes & USB_SCD_SELF_POWERED);

	err = usbd_msg_register_cb(&usb_context, sample_msg_cb);

	if (err != 0) {
		LOG_ERR("Failed to register message callback");
		return err;
	}

#if CONFIG_SAMPLE_USBD_20_EXTENSION_DESC
	(void)usbd_device_set_bcd_usb(&usb_context, USBD_SPEED_FS, 0x0201);

	err = usbd_add_descriptor(&usb_context, &sample_usbext);

	if (err != 0) {
		LOG_ERR("Failed to add USB 2.0 Extension Descriptor");
		return err;
	}
#endif

	err = usbd_init(&usb_context);

	if (err != 0) {
		LOG_ERR("Failed to initialize device support");
		return err;
	}

	if (!usbd_can_detect_vbus(&usb_context)) {
		err = usbd_enable(&usb_context);

		if (err != 0) {
			LOG_ERR("Failed to enable device support");
			return err;
		}
	}

	return 0;
}

static void sample_msg_cb(struct usbd_context *const ctx, const struct usbd_msg *msg)
{
	if (usbd_can_detect_vbus(ctx)) {
		if (msg->type == USBD_MSG_VBUS_READY) {
			usbd_enable(ctx);
		} else if (msg->type == USBD_MSG_VBUS_REMOVED) {
			usbd_disable(ctx);
		}
	}
}
