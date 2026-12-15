/*
 * Copyright (c) 2022-2026, Jamie M.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/device.h>
#include <zephyr/sys/ring_buffer.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/drivers/led_strip.h>
#include <zephyr/usb/usb_device.h>
#include <zephyr/usb/usbd.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(adalight_rgb, CONFIG_ADALIGHT_RGB_LOG_LEVEL);

/* USB CDC device setup */
#define USB_CDC_NODE		DT_ALIAS(usb_cdc)

/* LED strip device setup */
#define LED_STRIP_NODE		DT_ALIAS(led_strip)
#define LED_STRIP_PIXELS	DT_PROP(LED_STRIP_NODE, chain_length)

/* 3 bytes per LED, 6 bytes header, allow enough for 6 messages in ring buffer and 2 messages for processing */
#define HEADER_SIZE 6
#define COLOURS_PER_LED 3
#define BUFFER_SIZE ((COLOURS_PER_LED * LED_STRIP_PIXELS) + HEADER_SIZE)
#define RING_BUF_SIZE (BUFFER_SIZE * 6)
#define DATA_BUF_SIZE (BUFFER_SIZE * 2)

#if !DT_NODE_HAS_STATUS(USB_CDC_NODE, okay)
#error "Missing usb_cdc alias"
#endif

#if !DT_NODE_HAS_STATUS(LED_STRIP_NODE, okay)
#error "Missing led_strip alias"
#endif

static uint8_t ring_buffer[RING_BUF_SIZE];
static struct ring_buf ringbuf;
static struct led_rgb pixels[LED_STRIP_PIXELS];
static const struct device *led_strip = DEVICE_DT_GET(LED_STRIP_NODE);

static uint8_t buffer_true[DATA_BUF_SIZE];
static struct led_rgb pixels2[LED_STRIP_PIXELS];

static bool load_from_true_buffer;

static K_SEM_DEFINE(data_ready_sem, 0, 1);

static struct k_timer load_next_buffer_timer;

/* Will log and output details on interrupts handled */
//#define CALL_DEBUGGING

#ifdef CALL_DEBUGGING
static struct k_timer call_debugging_timer;
static uint32_t calls1 = 0;
static uint32_t calls2 = 0;
#endif

static void interrupt_handler(const struct device *dev, void *user_data)
{
	ARG_UNUSED(user_data);

	while (1) {
		uart_irq_update(dev);

#ifdef CALL_DEBUGGING
		++calls1;
#endif
		if (uart_irq_is_pending(dev) <= 0) {
			return;
		}

		if (uart_irq_rx_ready(dev)) {
			int recv_len, rb_len;
			uint8_t buffer[DATA_BUF_SIZE];
			size_t len = MIN(ring_buf_space_get(&ringbuf), sizeof(buffer));

#ifdef CALL_DEBUGGING
			++calls2;
#endif

			recv_len = uart_fifo_read(dev, buffer, len);

			rb_len = ring_buf_put(&ringbuf, buffer, recv_len);

			if (rb_len < recv_len) {
				LOG_ERR("Drop %u bytes", recv_len - rb_len);
			}

			if (rb_len >= 1 && ring_buf_size_get(&ringbuf) > HEADER_SIZE) {
				uint8_t i = 0;
				struct led_rgb colour;

				/* Check received data and search for 'Ada' header */
				rb_len = ring_buf_peek(&ringbuf, buffer, sizeof(buffer));

				while (i < rb_len && (buffer[i] != 'A' || buffer[i+1] != 'd' || buffer[i+2] != 'a')) {
					++i;
				}

				if ((rb_len - i) <= HEADER_SIZE) {
					/* Insufficient data for a single message, skip */
					continue;
				}

				if (buffer[i] == 'A' && buffer[i+1] == 'd' && buffer[i+2] == 'a' /*&& buffer[i+5] == (buffer[i+3] ^ buffer[i+4] ^ 0x55)*/) {
					/* Received valid header, check for number of LEDs */
					uint16_t led_count = ((((uint16_t)buffer[i+3]) << 8) | (uint16_t)buffer[i+4]) + 1;

					if ((rb_len - i) < (led_count * COLOURS_PER_LED) + HEADER_SIZE) {
						/* Need next USB message for full LED data */
						continue;
					}

					if (led_count > LED_STRIP_PIXELS) {
						led_count = LED_STRIP_PIXELS;
					}

//move below code to main function
//then add code that does average, data input of 15fps -> output 2x = 30fps

load_from_true_buffer = true;
k_sem_give(&data_ready_sem);
				} else {
					if (buffer[i] == 'A' && buffer[i+1] == 'd' && buffer[i+2] == 'a' && buffer[i+5] != (buffer[i+3] ^ buffer[i+4] ^ 0x55)) {
						LOG_ERR("Invalid checksum: %02x, expected: %02x", buffer[i+5], (buffer[i+3] ^ buffer[i+4] ^ 0x55));
						rb_len = ring_buf_get(&ringbuf, buffer, 3);
					} else {
						LOG_ERR("Invalid data: %02x%02x%02x", buffer[i], buffer[i+1], buffer[i+2]);
					}
				}
			}
		}
	}
}

void load_next_buffer(struct k_timer *timer_id)
{
	k_sem_give(&data_ready_sem);
}

#ifdef CALL_DEBUGGING
static void call_debugging_output(struct k_timer *timer_id)
{
	int rb_len;
	uint8_t output_buffer[128];

	rb_len = ring_buf_peek(&ringbuf, output_buffer, sizeof(output_buffer));

	LOG_ERR("Calls: %d, %d, ring buf: %d bytes", calls1, calls2, rb_len);

	calls1 = 0;
	calls2 = 0;

	if (rb_len > 0) {
		LOG_HEXDUMP_ERR(output_buffer, rb_len, "data");
	}
}
#endif

//TODO: move to header file
extern int usb_device_setup(void);

int main(void)
{
	int ret;
	const struct device *usb_cdc = DEVICE_DT_GET(USB_CDC_NODE);

k_timer_init(&load_next_buffer_timer, load_next_buffer, NULL);

	if (!device_is_ready(usb_cdc)) {
		LOG_ERR("CDC ACM device is not ready");
		return 0;
	}

	ret = usb_device_setup();

	if (ret != 0) {
		return 0;
	}

	ring_buf_init(&ringbuf, sizeof(ring_buffer), ring_buffer);

	/* Delay a short time for USB setup to complete */
	k_busy_wait(500000);

	uart_irq_callback_set(usb_cdc, interrupt_handler);
	uart_irq_rx_enable(usb_cdc);

#ifdef CALL_DEBUGGING
	k_timer_init(&call_debugging_timer, call_debugging_output, NULL);
	k_timer_start(&call_debugging_timer, K_SECONDS(60), K_SECONDS(60));
#endif

	uint16_t led_count;

	while (1) {
		int rc;
		uint8_t i = 0;
		struct led_rgb colour;

		k_sem_take(&data_ready_sem, K_FOREVER);

		if (load_from_true_buffer == true)
		{
			k_timer_stop(&load_next_buffer_timer);

			/*rb_len =*/ ring_buf_get(&ringbuf, buffer_true, sizeof(buffer_true));
			led_count = ((((uint16_t)buffer_true[i+3]) << 8) | (uint16_t)buffer_true[i+4]) + 1;

			/* We have the required data */
//			memset(&pixels, 0x00, (sizeof(pixels) / sizeof(pixels[0]) * led_count));
//			memset(&pixels, 0x00, (sizeof(pixels) / sizeof(pixels[0])));
//			memset(&pixels, 0x00, sizeof(pixels));

			/* Move to start of data */
			i += HEADER_SIZE;
			uint8_t pos = 0;

			while (pos < led_count) {
				if (pixels[pos].r == buffer_true[i]) {
					pixels2[pos].r = buffer_true[i];
				} else {
					uint8_t tmp = (uint8_t)abs((int16_t)pixels[pos].r - (int16_t)buffer_true[i]) / 2;

					if (pixels[pos].r > buffer_true[i]) {
						pixels2[pos].r = buffer_true[i] + tmp;
					} else {
						pixels2[pos].r = buffer_true[i] - tmp;
					}
				}

				if (pixels[pos].g == buffer_true[i + 1]) {
					pixels2[pos].g = buffer_true[i + 1];
				} else {
					uint8_t tmp = (uint8_t)abs((int16_t)pixels[pos].g - (int16_t)buffer_true[i + 1]) / 2;

					if (pixels[pos].g > buffer_true[i + 1]) {
						pixels2[pos].g = buffer_true[i + 1] + tmp;
					} else {
						pixels2[pos].g = buffer_true[i + 1] - tmp;
					}
				}

				if (pixels[pos].b == buffer_true[i + 2]) {
					pixels2[pos].b = buffer_true[i + 2];
				} else {
					uint8_t tmp = (uint8_t)abs((int16_t)pixels[pos].b - (int16_t)buffer_true[i + 2]) / 2;

					if (pixels[pos].b > buffer_true[i + 2]) {
						pixels2[pos].b = buffer_true[i + 2] + tmp;
					} else {
						pixels2[pos].b = buffer_true[i + 2] - tmp;
					}
				}

				pixels[pos].r = buffer_true[i];
				pixels[pos].g = buffer_true[i+1];
				pixels[pos].b = buffer_true[i+2];
				i += 3;
				++pos;
			}

//			memset(&pixels[pos], 0x00, sizeof(pixels) - (sizeof(pixels[0]) * pos));
//			memset(&pixels2[pos], 0x00, sizeof(pixels) - (sizeof(pixels[0]) * pos));

//start timer, 30fps = 33333us 
//k_timer_start(&load_next_buffer_timer, K_USEC(33333), K_NO_WAIT);
//60fps
k_timer_start(&load_next_buffer_timer, K_USEC(16777), K_NO_WAIT);
			rc = led_strip_update_rgb(led_strip, pixels2, led_count);

load_from_true_buffer = false;
		} else {
			rc = led_strip_update_rgb(led_strip, pixels, led_count);
		}


		if (rc != 0) {
			LOG_ERR("Update failed: %d", rc);
		}
	}

	return 0;
}
