#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_lcd_co5300.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "CST820_TEST";

/* ============================================================================
 * Hardware Pinout: Waveshare ESP32-S3-Touch-AMOLED-1.75 + Huaxia H0175Y003AMT003 V1
 * ============================================================================ */
#define LCD_HOST            SPI2_HOST
#define LCD_H_RES           466
#define LCD_V_RES           466
#define LCD_X_GAP           6
#define LCD_Y_GAP           0

#define PIN_LCD_CS          GPIO_NUM_12
#define PIN_LCD_PCLK        GPIO_NUM_38
#define PIN_LCD_DATA0       GPIO_NUM_4
#define PIN_LCD_DATA1       GPIO_NUM_5
#define PIN_LCD_DATA2       GPIO_NUM_6
#define PIN_LCD_DATA3       GPIO_NUM_7
#define PIN_LCD_RST         GPIO_NUM_39
#define PIN_LCD_TE          GPIO_NUM_13

#define TP_I2C_PORT         I2C_NUM_0
#define PIN_TP_SCL          GPIO_NUM_14
#define PIN_TP_SDA          GPIO_NUM_15
#define PIN_TP_RST          GPIO_NUM_40
#define PIN_TP_INT          GPIO_NUM_11

#define CST820_I2C_ADDR     0x15
#define CST820_REG_GESTURE  0x01
#define CST820_REG_CHIP_ID  0xA7
#define CST820_REG_AUTO_SLP 0xFE

#define STRIP_LINES         20

/* Clear button region at the bottom of the screen */
#define CLEAR_BTN_X1        200
#define CLEAR_BTN_Y1        380
#define CLEAR_BTN_X2        266
#define CLEAR_BTN_Y2        420

/* Colors in RGB888 */
#define COLOR_BG_NAVY       0x0B1528
#define COLOR_WHITE         0xFFFFFF
#define COLOR_RED           0xFF2B2B
#define COLOR_GREEN         0x00E676
#define COLOR_BLUE          0x2979FF
#define COLOR_YELLOW        0xFFD600
#define COLOR_AMBER         0xFFA000
#define COLOR_CYAN          0x00E5FF

static esp_lcd_panel_handle_t s_panel_handle = NULL;
static SemaphoreHandle_t s_trans_done_sem = NULL;
static uint16_t *s_strip_buf = NULL;

static const co5300_lcd_init_cmd_t s_lcd_init_cmds[] = {
    {0x11, (uint8_t[]){0x00}, 0, 120},
    {0xC4, (uint8_t[]){0x80}, 1, 0},
    {0x3A, (uint8_t[]){0x55}, 1, 0},
    {0x35, (uint8_t[]){0x00}, 1, 0},
    {0x53, (uint8_t[]){0x20}, 1, 0},
    {0x51, (uint8_t[]){0xFF}, 1, 0},
    {0x63, (uint8_t[]){0xFF}, 1, 0},
    {0x29, (uint8_t[]){0x00}, 0, 20},
};

static bool IRAM_ATTR lcd_on_color_trans_done(esp_lcd_panel_io_handle_t panel_io,
                                              esp_lcd_panel_io_event_data_t *edata,
                                              void *user_ctx)
{
    BaseType_t high_task_awoken = pdFALSE;
    if (s_trans_done_sem != NULL) {
        xSemaphoreGiveFromISR(s_trans_done_sem, &high_task_awoken);
    }
    return high_task_awoken == pdTRUE;
}

static inline uint16_t rgb888_to_be_rgb565(uint32_t rgb888)
{
    uint16_t r = (uint16_t)((rgb888 >> 16) & 0xFF);
    uint16_t g = (uint16_t)((rgb888 >> 8) & 0xFF);
    uint16_t b = (uint16_t)(rgb888 & 0xFF);
    uint16_t c = (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
    return (uint16_t)((c >> 8) | (c << 8));
}

/* CO5300 QSPI requires x1, y1, x2, y2 to be aligned to 2-pixel boundaries. */
static void lcd_fill_rect(int x1, int y1, int x2, int y2, uint32_t rgb888)
{
    if (s_panel_handle == NULL || s_strip_buf == NULL) {
        return;
    }

    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    if (x2 > LCD_H_RES) x2 = LCD_H_RES;
    if (y2 > LCD_V_RES) y2 = LCD_V_RES;

    x1 &= ~1;
    y1 &= ~1;
    x2 = (x2 + 1) & ~1;
    y2 = (y2 + 1) & ~1;

    if (x2 > LCD_H_RES) x2 = LCD_H_RES & ~1;
    if (y2 > LCD_V_RES) y2 = LCD_V_RES & ~1;
    if (x1 >= x2 || y1 >= y2) {
        return;
    }

    int width = x2 - x1;
    uint16_t color = rgb888_to_be_rgb565(rgb888);

    for (int y = y1; y < y2; y += STRIP_LINES) {
        int chunk_h = y2 - y;
        if (chunk_h > STRIP_LINES) {
            chunk_h = STRIP_LINES;
        }
        int total_px = width * chunk_h;
        for (int i = 0; i < total_px; i++) {
            s_strip_buf[i] = color;
        }
        ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(s_panel_handle, x1, y, x2, y + chunk_h, s_strip_buf));
        xSemaphoreTake(s_trans_done_sem, portMAX_DELAY);
    }
}

static void draw_status_bar(bool cst820_ready)
{
    uint32_t bar_color = cst820_ready ? COLOR_GREEN : COLOR_AMBER;
    lcd_fill_rect(140, 28, 326, 48, bar_color);
}

static void draw_base_screen(bool cst820_ready)
{
    /* Background */
    lcd_fill_rect(0, 0, LCD_H_RES, LCD_V_RES, COLOR_BG_NAVY);

    /* Center crosshair */
    lcd_fill_rect(232, 80, 234, 360, COLOR_WHITE);
    lcd_fill_rect(80, 232, 386, 234, COLOR_WHITE);

    /* Four corner orientation markers inside circular visible area */
    lcd_fill_rect(90, 90, 114, 114, COLOR_RED);       /* Top-Left */
    lcd_fill_rect(352, 90, 376, 114, COLOR_GREEN);    /* Top-Right */
    lcd_fill_rect(90, 352, 114, 376, COLOR_BLUE);     /* Bottom-Left */
    lcd_fill_rect(352, 352, 376, 376, COLOR_YELLOW);  /* Bottom-Right */

    /* Top status bar: Amber = waiting for CST820, Green = CST820 responding */
    draw_status_bar(cst820_ready);

    /* Bottom CLEAR button */
    lcd_fill_rect(CLEAR_BTN_X1, CLEAR_BTN_Y1, CLEAR_BTN_X2, CLEAR_BTN_Y2, COLOR_RED);
}

static void lcd_init(void)
{
    ESP_LOGI(TAG, "Initializing CO5300 QSPI display (466x466, x_gap=%d)", LCD_X_GAP);

    s_trans_done_sem = xSemaphoreCreateBinary();
    assert(s_trans_done_sem != NULL);

    s_strip_buf = heap_caps_malloc(LCD_H_RES * STRIP_LINES * sizeof(uint16_t), MALLOC_CAP_DMA);
    assert(s_strip_buf != NULL);

    const spi_bus_config_t buscfg = CO5300_PANEL_BUS_QSPI_CONFIG(
        PIN_LCD_PCLK,
        PIN_LCD_DATA0,
        PIN_LCD_DATA1,
        PIN_LCD_DATA2,
        PIN_LCD_DATA3,
        LCD_H_RES * STRIP_LINES * sizeof(uint16_t)
    );
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &buscfg, SPI_DMA_CH_AUTO));

    esp_lcd_panel_io_handle_t io_handle = NULL;
    const esp_lcd_panel_io_spi_config_t io_config = CO5300_PANEL_IO_QSPI_CONFIG(
        PIN_LCD_CS,
        lcd_on_color_trans_done,
        NULL
    );
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_config, &io_handle));

    const co5300_vendor_config_t vendor_config = {
        .init_cmds = s_lcd_init_cmds,
        .init_cmds_size = sizeof(s_lcd_init_cmds) / sizeof(s_lcd_init_cmds[0]),
        .flags = {
            .use_qspi_interface = 1,
        },
    };
    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = PIN_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = &vendor_config,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_co5300(io_handle, &panel_config, &s_panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(s_panel_handle, LCD_X_GAP, LCD_Y_GAP));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel_handle, true));
}

static const char *identify_i2c_device(uint8_t addr)
{
    switch (addr) {
    case 0x15: return "CST820 / CST816 Touch IC (TARGET)";
    case 0x18: return "ES8311 Audio Codec";
    case 0x20: return "TCA9554 I/O Expander";
    case 0x34: return "AXP2101 PMIC";
    case 0x38: return "FT3168 / FT6336 Touch IC";
    case 0x40: return "ES7210 Audio ADC";
    case 0x51: return "PCF85063 RTC";
    case 0x5A: return "CST9217 Touch IC (Original screen)";
    case 0x6B: return "QMI8658 6-Axis IMU";
    default:   return "Unknown I2C device";
    }
}

static void scan_i2c_bus(i2c_master_bus_handle_t bus)
{
    ESP_LOGI(TAG, "Scanning I2C bus (SCL=GPIO%d, SDA=GPIO%d)...", PIN_TP_SCL, PIN_TP_SDA);
    int found = 0;
    for (uint8_t addr = 0x08; addr <= 0x77; addr++) {
        if (i2c_master_probe(bus, addr, 30) == ESP_OK) {
            ESP_LOGI(TAG, "  Found 0x%02X -> %s", addr, identify_i2c_device(addr));
            found++;
        }
    }
    ESP_LOGI(TAG, "I2C scan complete, %d device(s) found.", found);
}

static void touch_hw_reset(void)
{
    gpio_config_t rst_cfg = {
        .pin_bit_mask = 1ULL << PIN_TP_RST,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&rst_cfg));

    gpio_config_t int_cfg = {
        .pin_bit_mask = 1ULL << PIN_TP_INT,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&int_cfg));

    gpio_set_level(PIN_TP_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(PIN_TP_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(60));
}

static esp_err_t cst820_read_reg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *out, size_t len)
{
    return i2c_master_transmit_receive(dev, &reg, 1, out, len, 40);
}

static esp_err_t cst820_write_reg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = {reg, val};
    return i2c_master_transmit(dev, buf, sizeof(buf), 40);
}

static bool cst820_try_init_info(i2c_master_dev_handle_t dev)
{
    uint8_t info[3] = {0};
    if (cst820_read_reg(dev, CST820_REG_CHIP_ID, info, sizeof(info)) != ESP_OK) {
        return false;
    }
    ESP_LOGI(TAG, "CST820 detected! ChipID=0x%02X, ProjID=0x%02X, FwVer=0x%02X",
             info[0], info[1], info[2]);

    if (cst820_write_reg(dev, CST820_REG_AUTO_SLP, 0x01) == ESP_OK) {
        ESP_LOGI(TAG, "CST820 auto-sleep disabled (reg 0xFE = 0x01)");
    }
    return true;
}

void app_main(void)
{
    ESP_LOGI(TAG, "=== ESP32-S3-Touch-AMOLED-1.75 + Huaxia CST820 Touch Test ===");

    lcd_init();
    draw_base_screen(false);

    touch_hw_reset();

    i2c_master_bus_handle_t i2c_bus = NULL;
    const i2c_master_bus_config_t bus_cfg = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = TP_I2C_PORT,
        .scl_io_num = PIN_TP_SCL,
        .sda_io_num = PIN_TP_SDA,
        .glitch_ignore_cnt = 7,
        .flags = {
            .enable_internal_pullup = true,
        },
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &i2c_bus));

    scan_i2c_bus(i2c_bus);

    i2c_master_dev_handle_t tp_dev = NULL;
    const i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = CST820_I2C_ADDR,
        .scl_speed_hz = 100000,
    };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(i2c_bus, &dev_cfg, &tp_dev));

    bool cst820_ready = cst820_try_init_info(tp_dev);
    if (cst820_ready) {
        draw_status_bar(true);
    } else {
        ESP_LOGW(TAG, "CST820 did not ACK at boot (may be in standby sleep). Touch the screen to wake it.");
    }

    int last_int_level = gpio_get_level(PIN_TP_INT);
    ESP_LOGI(TAG, "Initial TP_INT (GPIO%d) level = %d", PIN_TP_INT, last_int_level);

    int64_t last_diag_us = esp_timer_get_time();
    bool was_clear_btn = false;

    while (1) {
        int int_level = gpio_get_level(PIN_TP_INT);
        if (int_level != last_int_level) {
            ESP_LOGI(TAG, "TP_INT (GPIO%d) changed: %d -> %d", PIN_TP_INT, last_int_level, int_level);
            last_int_level = int_level;
        }

        uint8_t tp_buf[6] = {0};
        if (cst820_read_reg(tp_dev, CST820_REG_GESTURE, tp_buf, sizeof(tp_buf)) == ESP_OK) {
            if (!cst820_ready) {
                cst820_ready = cst820_try_init_info(tp_dev);
                if (!cst820_ready) {
                    cst820_ready = true;
                }
                draw_status_bar(true);
            }

            uint8_t gesture = tp_buf[0];
            uint8_t fingers = tp_buf[1];
            uint8_t event = (tp_buf[2] >> 6) & 0x03;
            int x = ((tp_buf[2] & 0x0F) << 8) | tp_buf[3];
            int y = ((tp_buf[4] & 0x0F) << 8) | tp_buf[5];

            if (fingers > 0) {
                if (x >= LCD_H_RES) x = LCD_H_RES - 1;
                if (y >= LCD_V_RES) y = LCD_V_RES - 1;

                ESP_LOGI(TAG, "TOUCH: fingers=%u event=%u gesture=0x%02X X=%d Y=%d",
                         fingers, event, gesture, x, y);

                if (x >= CLEAR_BTN_X1 && x <= CLEAR_BTN_X2 &&
                    y >= CLEAR_BTN_Y1 && y <= CLEAR_BTN_Y2) {
                    if (!was_clear_btn) {
                        ESP_LOGI(TAG, "CLEAR button pressed, redrawing screen.");
                        draw_base_screen(cst820_ready);
                        was_clear_btn = true;
                    }
                } else {
                    was_clear_btn = false;
                    lcd_fill_rect(x - 7, y - 7, x + 7, y + 7, COLOR_CYAN);
                }
            } else {
                was_clear_btn = false;
            }
        } else if (!cst820_ready) {
            int64_t now_us = esp_timer_get_time();
            if ((now_us - last_diag_us) >= 5000000LL) {
                last_diag_us = now_us;
                bool p15 = (i2c_master_probe(i2c_bus, 0x15, 25) == ESP_OK);
                bool p38 = (i2c_master_probe(i2c_bus, 0x38, 25) == ESP_OK);
                bool p5a = (i2c_master_probe(i2c_bus, 0x5A, 25) == ESP_OK);
                ESP_LOGW(TAG, "Waiting for touch IC... probe 0x15(CST820)=%d, 0x38(FT3168)=%d, 0x5A(CST9217)=%d, TP_INT=%d",
                         p15, p38, p5a, int_level);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
