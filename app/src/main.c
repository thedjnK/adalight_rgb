//TODO: investigate why it seems to lock up randomly after e.g. 20 minutes and stop outputting anything, USB CDC ACM is stuck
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
static struct led_rgb pixels3[LED_STRIP_PIXELS];
static struct led_rgb pixels4[LED_STRIP_PIXELS];

static bool load_from_true_buffer;

static K_SEM_DEFINE(data_ready_sem, 0, 1);

static struct k_timer load_next_buffer_timer;

/* Will log and output details on interrupts handled */
#define CALL_DEBUGGING
//#define FPS_DEBUGGING

#ifdef CALL_DEBUGGING
#define CALL_DEBUGGING_TIME K_SECONDS(180)

static struct k_timer call_debugging_timer;
static uint32_t calls1 = 0;
static uint32_t calls2 = 0;
static uint32_t output1 = 0;
static uint32_t output2 = 0;
static uint32_t output3 = 0;
static uint32_t output4 = 0;
#endif

static uint8_t other_buffer_pos = 0;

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

//TODO: get rid of ring buffer and replace with normal buffer
			rb_len = ring_buf_put(&ringbuf, buffer, recv_len);

			if (rb_len < recv_len) {
				LOG_ERR("Drop %u bytes", recv_len - rb_len);
			}

			if (rb_len >= 1 && ring_buf_size_get(&ringbuf) > HEADER_SIZE) {
				uint8_t i = 0;

				/* Check received data and search for 'Ada' header */
				rb_len = ring_buf_peek(&ringbuf, buffer, sizeof(buffer));

				while (i < rb_len && (buffer[i] != 'A' || buffer[i+1] != 'd' || buffer[i+2] != 'a')) {
					++i;
				}

				if ((rb_len - i) <= HEADER_SIZE) {
					/* Insufficient data for a single message, skip */
					continue;
				}

//TODO: see if implementing custom protocol in prismatik is better idea. Commands: set fps, set LEDs, turn LEDs off
				if (buffer[i] == 'A' && buffer[i+1] == 'd' && buffer[i+2] == 'a' && buffer[i+5] == (buffer[i+3] ^ buffer[i+4] ^ 0x55)) {
					/* Received valid header, check for number of LEDs */
					uint16_t led_count = ((((uint16_t)buffer[i+3]) << 8) | (uint16_t)buffer[i+4]) + 1;

					if ((rb_len - i) < (led_count * COLOURS_PER_LED) + HEADER_SIZE) {
						/* Need next USB message for full LED data */
						continue;
					}

					if (led_count > LED_STRIP_PIXELS) {
						led_count = LED_STRIP_PIXELS;
					}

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
void heap_debug();
static void call_debugging_output(struct k_timer *timer_id)
{
	int rb_len;
	uint8_t output_buffer[128];

	rb_len = ring_buf_peek(&ringbuf, output_buffer, sizeof(output_buffer));

	LOG_ERR("Calls: %d, %d, outputs: %d, %d, %d, %d ring buf: %d bytes", calls1, calls2, output1, output2, output3, output4, rb_len);

	calls1 = 0;
	calls2 = 0;
	output1 = 0;
	output2 = 0;
	output3 = 0;
	output4 = 0;

	if (rb_len > 0) {
		LOG_HEXDUMP_ERR(output_buffer, rb_len, "data");
	}

//TODO: add define check
	heap_debug();
}
#endif

//TODO: move to header file
extern int light_usb_device_setup(void);

int main(void)
{
	int ret;
	const struct device *usb_cdc = DEVICE_DT_GET(USB_CDC_NODE);
	uint16_t led_count = 0;

	if (!device_is_ready(usb_cdc)) {
		LOG_ERR("CDC ACM device is not ready");
		return 0;
	}

	ret = light_usb_device_setup();

	if (ret != 0) {
		return 0;
	}

	ring_buf_init(&ringbuf, sizeof(ring_buffer), ring_buffer);

	k_timer_init(&load_next_buffer_timer, load_next_buffer, NULL);

	/* Delay a short time for USB setup to complete */
	k_busy_wait(500000);

	uart_irq_callback_set(usb_cdc, interrupt_handler);
	uart_irq_rx_enable(usb_cdc);

#ifdef CALL_DEBUGGING
	k_timer_init(&call_debugging_timer, call_debugging_output, NULL);
	k_timer_start(&call_debugging_timer, CALL_DEBUGGING_TIME, CALL_DEBUGGING_TIME);
#endif

//TODO: move to top of scope
//	uint32_t uptimes[8];
	uint32_t uptimes[16];
	uint8_t current_uptime = 0;
//TODO: move to defines
	uint32_t wait_time = 25000/4;

	while (1) {
		int rc;
		uint8_t i = 0;

		k_sem_take(&data_ready_sem, K_FOREVER);

		if (load_from_true_buffer == true) {
			k_timer_stop(&load_next_buffer_timer);

			/* Calculate wait time (FPS) for interspace generated fames */
			uptimes[current_uptime++] = (uint32_t)k_uptime_ticks();

#if 1
			if (current_uptime >= 2) {
				if (uptimes[current_uptime - 2] > uptimes[current_uptime - 1]) {
					/* Wraparound */
					current_uptime = 0;
				} else if (((uptimes[current_uptime - 1] - uptimes[current_uptime - 2]) / CONFIG_SYS_CLOCK_TICKS_PER_SEC) > 3) {
					/* Large time difference likely because LEDs were turned off, clear previous entries */
//					memmove(uptimes, &uptimes[current_uptime - 1], (sizeof(uptimes[0]) * (ARRAY_SIZE(uptimes) - (current_uptime - 1))));
					uptimes[0] = uptimes[current_uptime - 1];
					current_uptime = 1;
					wait_time = 25000;
				}
			}
#endif

			if (current_uptime >= ARRAY_SIZE(uptimes)) {
				uint32_t total_check = 0;

				while (current_uptime > 1) {
					--current_uptime;
					total_check += uptimes[current_uptime] - uptimes[current_uptime - 1];
				}

				total_check /= ARRAY_SIZE(uptimes);

				current_uptime = 0;
//822 ticks, / 32768 = 0.025 = 25ms, 1/25 = 40fps
				wait_time = (total_check * 1000000 / CONFIG_SYS_CLOCK_TICKS_PER_SEC) / 4;
#ifdef FPS_DEBUGGING
				LOG_ERR("Tick: %d, wait_time: %d", total_check, wait_time);
#endif

				if (wait_time < 5400) {
					wait_time = 5400;
				} else if (wait_time > 25000) {
					wait_time = 25000;
				}
			}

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
					pixels3[pos].r = buffer_true[i];
					pixels4[pos].r = buffer_true[i];
				} else {
					uint8_t tmp = (uint8_t)abs((int16_t)pixels[pos].r - (int16_t)buffer_true[i]) / 2;
					uint8_t tmp2 = tmp / 2;

					if (pixels[pos].r > buffer_true[i]) {
						pixels2[pos].r = buffer_true[i] + tmp2;
						pixels3[pos].r = buffer_true[i] + tmp;
						pixels4[pos].r = buffer_true[i] + tmp + tmp2;
					} else {
						pixels2[pos].r = buffer_true[i] - tmp2;
						pixels3[pos].r = buffer_true[i] - tmp;
						pixels4[pos].r = buffer_true[i] - tmp - tmp2;
					}
				}

				if (pixels[pos].g == buffer_true[i + 1]) {
					pixels2[pos].g = buffer_true[i + 1];
					pixels3[pos].g = buffer_true[i + 1];
					pixels4[pos].g = buffer_true[i + 1];
				} else {
					uint8_t tmp = (uint8_t)abs((int16_t)pixels[pos].g - (int16_t)buffer_true[i + 1]) / 2;
					uint8_t tmp2 = tmp / 2;

					if (pixels[pos].g > buffer_true[i + 1]) {
						pixels2[pos].g = buffer_true[i + 1] + tmp2;
						pixels3[pos].g = buffer_true[i + 1] + tmp;
						pixels4[pos].g = buffer_true[i + 1] + tmp + tmp2;
					} else {
						pixels2[pos].g = buffer_true[i + 1] - tmp2;
						pixels3[pos].g = buffer_true[i + 1] - tmp;
						pixels4[pos].g = buffer_true[i + 1] - tmp - tmp2;
					}
				}

				if (pixels[pos].b == buffer_true[i + 2]) {
					pixels2[pos].b = buffer_true[i + 2];
					pixels3[pos].b = buffer_true[i + 2];
					pixels4[pos].b = buffer_true[i + 2];
				} else {
					uint8_t tmp = (uint8_t)abs((int16_t)pixels[pos].b - (int16_t)buffer_true[i + 2]) / 2;
					uint8_t tmp2 = tmp / 2;

					if (pixels[pos].b > buffer_true[i + 2]) {
						pixels2[pos].b = buffer_true[i + 2] + tmp2;
						pixels3[pos].b = buffer_true[i + 2] + tmp;
						pixels4[pos].b = buffer_true[i + 2] + tmp + tmp2;
					} else {
						pixels2[pos].b = buffer_true[i + 2] - tmp2;
						pixels3[pos].b = buffer_true[i + 2] - tmp;
						pixels4[pos].b = buffer_true[i + 2] - tmp - tmp2;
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
//k_timer_start(&load_next_buffer_timer, K_USEC(12500), K_USEC(12500));
//60fps
//k_timer_start(&load_next_buffer_timer, K_USEC(16777), K_NO_WAIT);
//120fps ?
//k_timer_start(&load_next_buffer_timer, K_USEC(6230), K_USEC(6230));
k_timer_start(&load_next_buffer_timer, K_USEC(wait_time), K_USEC(wait_time));

//TODO: optimisation of moving update to separate thread, generate first set of pixel data, call update, then generate the other 2
			rc = led_strip_update_rgb(led_strip, pixels2, led_count);
#ifdef CALL_DEBUGGING
++output1;
#endif

other_buffer_pos = 0;
load_from_true_buffer = false;
		} else {
if (other_buffer_pos == 0) {
			rc = led_strip_update_rgb(led_strip, pixels3, led_count);
#ifdef CALL_DEBUGGING
++output2;
#endif
++other_buffer_pos;
} else if (other_buffer_pos == 1) {
			rc = led_strip_update_rgb(led_strip, pixels4, led_count);
#ifdef CALL_DEBUGGING
++output3;
#endif
++other_buffer_pos;
} else {
			k_timer_stop(&load_next_buffer_timer);
			rc = led_strip_update_rgb(led_strip, pixels, led_count);
#ifdef CALL_DEBUGGING
++output4;
#endif
}
		}


		if (rc != 0) {
			LOG_ERR("Update failed: %d", rc);
		}
	}

	return 0;
}

#if 1
#include <zephyr/sys/sys_heap.h>
void heap_debug()
{
	struct sys_heap **heap;
	int heap_elements;
	heap_elements = sys_heap_array_get(&heap);
	int i = 0;

	while (i < heap_elements) {
		struct sys_memory_stats heap_stats;
		uint32_t heap_total_size;
		int rc;

		rc = sys_heap_runtime_stats_get(heap[i], &heap_stats);

		if (rc != 0) {
			LOG_ERR("Failed to get heap stats from address %p: %d", heap[i], rc);
			++i;
			continue;
		}

		heap_total_size = heap_stats.allocated_bytes + heap_stats.free_bytes;

		LOG_ERR("heap %i, total: %d, free: %d, allocated: %d, max allocated: %d, max free: %d", i, heap_total_size, heap_stats.free_bytes, heap_stats.allocated_bytes, heap_stats.max_allocated_bytes, (heap_total_size - heap_stats.max_allocated_bytes));

		++i;
	}
}
#endif
