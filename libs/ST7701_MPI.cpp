#include "ST7701_MPI.h"


ST7701_MPI::ST7701_MPI( uint8_t bits_per_pixel ){
    ESP_LOGI(TAG, "=== Start ST7701 ===");

    // Поддерживаем только 16 / 18 / 24 бит (кратные байтам форматы)
    if (bits_per_pixel != 16 && bits_per_pixel != 18 && bits_per_pixel != 24) {
        ESP_LOGE(TAG, "Unsupported bits_per_pixel=%d, falling back to 16", bits_per_pixel);
        bits_per_pixel = 16;
    }
    this->bits_per_pixel = bits_per_pixel;

    this->init();
}

void ST7701_MPI::backlight_init(void) {
    ledc_timer_config_t timer = {
        .speed_mode      = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num       = LEDC_TIMER_0,
        .freq_hz         = 5000,
        .clk_cfg         = LEDC_AUTO_CLK,
        .deconfigure     = false,
    };
    ledc_timer_config(&timer);
    ledc_channel_config_t ch = {
        .gpio_num   = LCD_BACKLIGHT_GPIO,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel    = LEDC_CHANNEL_0,
        .intr_type  = LEDC_INTR_DISABLE,
        .timer_sel  = LEDC_TIMER_0,
        .duty       = 0,
        .hpoint     = 0,
        .sleep_mode = LEDC_SLEEP_MODE_NO_ALIVE_NO_PD,
        .flags      = {},
    };
    ledc_channel_config(&ch);
}


void ST7701_MPI::backlight_set(int percent) {
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, (1023 * percent) / 100);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

void ST7701_MPI::init(){
    ESP_LOGI(TAG, "STEP 0: LDO3 for D-PHY");
    esp_ldo_channel_handle_t ldo_mipi = NULL;
    esp_ldo_channel_config_t ldo_cfg = {
        .chan_id    = MIPI_DSI_PHY_PWR_LDO_CHAN,
        .voltage_mv = MIPI_DSI_PHY_PWR_LDO_VOLTAGE_MV,
    };
    ESP_ERROR_CHECK(esp_ldo_acquire_channel(&ldo_cfg, &ldo_mipi));

    ESP_LOGI(TAG, "STEP 1: DSI bus 750 Mbps (как в демо!)");
    esp_lcd_dsi_bus_handle_t mipi_dsi_bus = NULL;
    esp_lcd_dsi_bus_config_t bus_config = {
        .bus_id             = 0,
        .num_data_lanes     = 2,
        .phy_clk_src        = MIPI_DSI_PHY_CLK_SRC_DEFAULT,
        .lane_bit_rate_mbps = 750,      // <-- хардкод из bsp_display_new_with_handles
        .flags              = {},
    };
    ESP_ERROR_CHECK(esp_lcd_new_dsi_bus(&bus_config, &mipi_dsi_bus));

    ESP_LOGI(TAG, "STEP 2: DBI IO");
    
    esp_lcd_dbi_io_config_t dbi_config = {
        .virtual_channel = 0,
        .lcd_cmd_bits    = 8,
        .lcd_param_bits  = 8,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_dbi(mipi_dsi_bus, &dbi_config, &io_handle));

    ESP_LOGI(TAG, "STEP 3: DPI (%d bpp)", bits_per_pixel);

    // ВАЖНО: формат пикселей DPI-контроллера должен СООТВЕТСТВОВАТЬ bits_per_pixel.
    // «Поплывшие» полосы в 18/24-битном режиме — это ровно тот случай, когда
    // panel_config.bits_per_pixel = 18/24 (драйвер ждёт 3 байта на пиксель),
    // а pixel_format остался RGB565 (DPI читает из framebuffer 2 байта на пиксель).
    lcd_color_rgb_pixel_format_t pix_fmt;
    switch (bits_per_pixel) {
        case 16:  pix_fmt = LCD_COLOR_PIXEL_FORMAT_RGB565; break; // 2 байта/пиксель
        case 18:  pix_fmt = LCD_COLOR_PIXEL_FORMAT_RGB888; break; // 3 байта/пиксель (RGB666)
        default:  pix_fmt = LCD_COLOR_PIXEL_FORMAT_RGB888; break; // 24 бит: тоже 3 байта/пиксель
    }

    esp_lcd_dpi_panel_config_t dpi_config = {
        .virtual_channel    = 0,
        .dpi_clk_src        = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = 28,
        .pixel_format       = pix_fmt,
        .num_fbs            = 1,   // в демо: CONFIG_BSP_LCD_DPI_BUFFER_NUMS
        .video_timing = {
            .h_size            = LCD_H_RES,
            .v_size            = LCD_V_RES,
            .hsync_pulse_width = 12,
            .hsync_back_porch  = 42,
            .hsync_front_porch = 42,
            .vsync_pulse_width = 2,
            .vsync_back_porch  = 8,
            .vsync_front_porch = 166,
        },
        .flags = { .use_dma2d = true },
    };

    ESP_LOGI(TAG, "STEP 4: panel");
    st7701_vendor_config_t vendor_config = {
        .init_cmds      = lcd_init_cmds,
        .init_cmds_size = (uint16_t)(sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0])),
        .mipi_config = {
            .dsi_bus    = mipi_dsi_bus,
            .dpi_config = &dpi_config,
        },
        .flags = {
            .use_mipi_interface = 1,
        },
    };

    lcd_rgb_element_order_t bgr = LCD_RGB_ELEMENT_ORDER_BGR;
    if (bits_per_pixel == 16){
        bgr = LCD_RGB_ELEMENT_ORDER_RGB;
    }

    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = LCD_RST_GPIO,      // GPIO5, как BSP_LCD_RST в демо
        .rgb_ele_order  = bgr,
        .bits_per_pixel = bits_per_pixel,
        .vendor_config  = &vendor_config,    // data_endian НЕ трогаем, как в демо
    };

    ESP_ERROR_CHECK(esp_lcd_new_panel_st7701(io_handle, &panel_config, &panel_handle));

    ESP_LOGI(TAG, "STEP 5: reset -> init");
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_handle));   // явно, как в демо

    // COLMOD (0x3A) — переключение глубины цвета самой панели ST7701.
    // Должен быть согласован с pixel_format DPI-контроллера и bits_per_pixel:
    //   0x55 = RGB565 (16 бит), 0x66 = RGB666 (18 бит), 0x77 = RGB888 (24 бит).
    // Драйвер esp_lcd_st7701 сам COLMOD не шлёт, поэтому делаем это здесь,
    // до команды Sleep Out (0x11) из списка инициализации.
    {
        uint8_t colmod;
        switch (bits_per_pixel) {
            case 16:  colmod = 0x55; break;
            case 18:  colmod = 0x66; break;
            default:  colmod = 0x77; break;
        }
        ESP_LOGI(TAG, "SET COLMOD 0x3A = 0x%02X (%d bpp)", colmod, bits_per_pixel);
        ESP_ERROR_CHECK(esp_lcd_panel_io_tx_param(io_handle, 0x3A, &colmod, 1));
    }

    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));


    backlight_init();
    backlight_set(100);
}

bool ST7701_MPI::init_touch(void)
{
    ESP_LOGI(TAG, "Touch: Hardware Reset sequence (Target Addr: 0x5D)");
    
    // 1. Настраиваем RST и INT как выходы для процедуры Reset
    gpio_config_t rst_cfg = {};
    rst_cfg.pin_bit_mask = BIT64(TOUCH_RST_GPIO);
    rst_cfg.mode = GPIO_MODE_OUTPUT;
    gpio_config(&rst_cfg);

    gpio_config_t int_cfg = {};
    int_cfg.pin_bit_mask = BIT64(TOUCH_INT_GPIO);
    int_cfg.mode = GPIO_MODE_OUTPUT;
    gpio_config(&int_cfg);

    // 2. Строгая последовательность Reset по даташиту GT911 для выбора адреса 0x5D
    // T1: INT и RST в низком уровне (>= 10ms)
    gpio_set_level(TOUCH_INT_GPIO, 0);
    gpio_set_level(TOUCH_RST_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(10)); 
    
    // T2: INT в высокий уровень (выбор адреса 0x5D!), RST всё ещё низкий
    gpio_set_level(TOUCH_INT_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(10)); 
    
    // T3: RST в высокий уровень
    gpio_set_level(TOUCH_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(10)); 
    
    // T4: Ожидание внутренней инициализации GT911 (>= 50ms)
    vTaskDelay(pdMS_TO_TICKS(100)); 
    
    // ВАЖНО: НЕ используем gpio_reset_pin() для INT!
    // На ESP32-P4 gpio_reset_pin() переводит пин в input-only БЕЗ подтяжки,
    // линия INT «висит», GT911 не выходит из стартового режима и NACK'ает
    // все I2C-транзакции (отсюда "i2c transaction failed" в read_cfg).
    // После выбора адреса оставляем INT обычным входом с pull-up.
    // НЕ делаем его OUTPUT_OD: драйвер gt911 в esp_lcd_touch_read_data() сам
    // переключает INT (output-low -> input) для строба координат, а OD-режим
    // конфликтовал с этим (линия могла залипаться, touch_cnt всегда 0).
    gpio_config_t int_final_cfg = {};
    int_final_cfg.pin_bit_mask = BIT64(TOUCH_INT_GPIO);
    int_final_cfg.mode = GPIO_MODE_INPUT;          // вход для строба read_data()
    int_final_cfg.pull_up_en = GPIO_PULLUP_ENABLE; // внутренний pull-up ~45k
    int_final_cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    int_final_cfg.intr_type = GPIO_INTR_DISABLE;
    gpio_config(&int_final_cfg);

    // 3. Создаем шину I2C
    ESP_LOGI(TAG, "Touch: create I2C bus (SDA=%d SCL=%d)", TOUCH_I2C_SDA, TOUCH_I2C_SCL);
    i2c_master_bus_config_t bus_cfg = {};
    bus_cfg.i2c_port       = I2C_NUM_1;
    bus_cfg.sda_io_num     = TOUCH_I2C_SDA;
    bus_cfg.scl_io_num     = TOUCH_I2C_SCL;
    bus_cfg.clk_source     = I2C_CLK_SRC_DEFAULT;
    bus_cfg.glitch_ignore_cnt = 7;
    
    // ВАЖНО: Включаем внутренние pull-up ESP32. 
    // Это уберет "фантомные" адреса (0x18, 0x36) из-за шума на шине.
    bus_cfg.flags.enable_internal_pullup = true; 
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &i2c_bus));

    // Сканирование для проверки (теперь должен найтись только 0x5D и, возможно, RTC 0x51)
    ESP_LOGI(TAG, "Touch: scan bus");
    for (uint8_t addr = 0x08; addr < 0x78; addr++) {
        if (i2c_master_probe(i2c_bus, addr, 10) == ESP_OK) {
            ESP_LOGI(TAG, "found 0x%02x", addr);
        }
    }

    // 4. Конфигурация IO (заполняем поля последовательно, чтобы C++ не ругался на порядок)
    esp_lcd_panel_io_handle_t tp_io = NULL;
    esp_lcd_panel_io_i2c_config_t io_cfg = {};   
    io_cfg.dev_addr            = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS; // 0x5D
    io_cfg.control_phase_bytes = 1;
    io_cfg.dc_bit_offset       = 0;
    io_cfg.lcd_cmd_bits        = 16;
    io_cfg.lcd_param_bits      = 8;
    io_cfg.flags.dc_low_on_data = 0;
    io_cfg.scl_speed_hz        = 100 * 1000; // ниже для надёжности по длинному FPC 
    
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(i2c_bus, &io_cfg, &tp_io));
    tp_io_handle = tp_io;   // сохраняем ДО создания драйвера: нужен для диагностики ниже

    // ========================================================================
    // Диагностика GT911 «в обход» драйвера (почему 0x814E всегда 0x00):
    //
    // В логах было TouchPad_ID:0x00,0x00,0x00 — это признак того, что конфиг
    // во FLASH чипа пуст/повреждён (или не читается по схеме драйвера). Тогда
    // чип работает с заводскими настройками, которые могут не совпадать с этой
    // панелью, и может находиться в режиме прерываний (Config1 bit7=1), при
    // котором строб INT (output-low -> input) игнорируется и 0x814E не
    // выставляется. Читаем конфиг из FLASH (0x8047, 200 байт по даташиту GT9xx):
    //   [0..3] Product_ID ('9','1','1','S'), [5..6] X, [7..8] Y,
    //   [9] MaxTouch, [196] FreshFlag(0xA0), [197] Config1 (bit7: 1=INT mode,
    //   0=coordinate polling), [198] StatusCopy, [199] CheckSum.
    // ========================================================================
    // ========================================================================
    // Флаг: был ли конфиг во FLASH повреждён/в режиме прерываний и перезаписан.
    // Если да — после создания драйвера сделаем программную перезагрузку GT911
    // (запись 0x00 в 0x804C), чтобы чип применил новый конфиг.
    bool gt911_cfg_rewritten = false;

    {
        uint8_t cfg[200] = {};
        esp_err_t err_rd = esp_lcd_panel_io_rx_param(tp_io, 0x8047, cfg, sizeof(cfg));
        if (err_rd != ESP_OK) {
            ESP_LOGE(TAG, "GT911: не удалось прочитать конфиг из FLASH (0x8047): %s",
                     esp_err_to_name(err_rd));
        } else {
            uint16_t x_res = (uint16_t)cfg[5] | ((uint16_t)cfg[6] << 8);
            uint16_t y_res = (uint16_t)cfg[7] | ((uint16_t)cfg[8] << 8);
            uint8_t sum = 0;
            for (int i = 1; i < 199; i++) sum += cfg[i];
            uint8_t crc_calc = (uint8_t)((~sum) + 1);
            ESP_LOGI(TAG, "GT911 FLASH cfg: ID='%c%c%c%c' X=%u Y=%u touch_max=%u "
                          "fresh=0x%02X config1=0x%02X crc_saved=0x%02X crc_calc=0x%02X%s",
                     cfg[0], cfg[1], cfg[2], cfg[3], x_res, y_res, cfg[9] & 0x0F,
                     cfg[196], cfg[197], cfg[199], crc_calc,
                     (memcmp(cfg, "911", 3) == 0) ? "" : "  <-- ID НЕ '911...'!");

            bool cfg_broken = (memcmp(cfg, "911", 3) != 0) ||
                              (x_res == 0 || x_res > 4096) ||
                              (y_res == 0 || y_res > 4096) ||
                              (cfg[196] != 0xA0 && cfg[196] != 0xE0);

            if (cfg_broken) {
                // Конфиг во FLASH повреждён/пуст. Собираем рабочий конфиг под эту
                // панель (480x800, до 5 точек, режим опроса координат) и прошиваем
                // его в FLASH чипа. Остальные поля — безопасные нули/типовые для
                // GT911 значения (как в типовых конфигах модулей Jingcai).
                memset(cfg, 0, sizeof(cfg));
                memcpy(cfg, "911C", 4);                 // Product_ID
                cfg[4]  = 0x00;                         // Firmware version
                cfg[5]  = LCD_H_RES & 0xFF;             // X resolution (low)
                cfg[6]  = LCD_H_RES >> 8;               // X resolution (high)
                cfg[7]  = LCD_V_RES & 0xFF;             // Y resolution (low)
                cfg[8]  = LCD_V_RES >> 8;               // Y resolution (high)
                cfg[9]  = 5;                            // MaxTouchNumber
                cfg[10] = 0x08; cfg[11] = 0x20;         // Touch/release thresholds
                cfg[12] = 0x00; cfg[13] = 0x00;         // Low-power report rate / delay
                cfg[14] = 0x0A; cfg[15] = 0x0A;         // Normal report rate (~10 мс)
                cfg[16] = 0x05; cfg[17] = 0x00;         // Debounce / filter
                cfg[18] = 0x40;                         // Large touch area upper limit
                cfg[19] = 0x30; cfg[20] = 0x03;         // Noise reduction (touch/control)
                cfg[21] = 0x05;                         // Screen light noise control
                cfg[22] = 0x00;                         // Temperature compensation
                cfg[23] = 0x10;                         // Frequency
                cfg[24] = 0x00; cfg[25] = 0x26;         // P space
                cfg[26] = 0x00; cfg[27] = 0x26;         // N space
                cfg[28] = 0x00;                         // Switch sensor block number
                cfg[29] = 0x00; cfg[30] = 0x00;         // Sensor unit 1/2
                cfg[31] = 0x00; cfg[32] = 0x00;         // Sensor unit 3/4 numbers
                cfg[33] = 0x00; cfg[34] = 0x00;         // Sensor unit 3/4
                cfg[42] = 0x28 | ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS; // IIC addr (0x5D<<1>>...)
                cfg[196] = 0xA0;                        // FreshFlag = normal
                cfg[197] = 0x00;                        // Config1: bit7=0 → coordinate polling
                cfg[198] = 0x00;                        // Status copy
                uint8_t s = 0;
                for (int i = 1; i < 199; i++) s += cfg[i];
                cfg[199] = (uint8_t)((~s) + 1);         // CheckSum

                ESP_LOGW(TAG, "GT911: конфиг во FLASH повреждён — записываем собранный конфиг");
                esp_err_t wr = esp_lcd_panel_io_tx_param(tp_io, 0x8047, cfg, sizeof(cfg));
                ESP_LOGI(TAG, "GT911 write cfg: %s", esp_err_to_name(wr));
                if (wr == ESP_OK) gt911_cfg_rewritten = true;

                // Проверяем, что запись прошла
                uint8_t rb[4] = {};
                esp_lcd_panel_io_rx_param(tp_io, 0x8047, rb, 4);
                ESP_LOGI(TAG, "GT911 ID after write: '%c%c%c%c'", rb[0], rb[1], rb[2], rb[3]);
            } else if (cfg[197] & 0x80) {
                // Конфиг цел, но включён режим прерываний: чип не реагирует на
                // строб INT в read_data() и 0x814E при опросе остаётся 0.
                // Переводим в режим опроса координат (bit7=0) с пересчётом CRC.
                ESP_LOGW(TAG, "GT911: Config1 bit7=1 (режим прерываний) — переключаем в polling");
                cfg[197] &= 0x7F;
                uint8_t s = 0;
                for (int i = 1; i < 199; i++) s += cfg[i];
                cfg[199] = (uint8_t)((~s) + 1);
                esp_err_t wr = esp_lcd_panel_io_tx_param(tp_io, 0x8047, cfg, sizeof(cfg));
                ESP_LOGI(TAG, "GT911 write cfg (polling): %s", esp_err_to_name(wr));
                if (wr == ESP_OK) gt911_cfg_rewritten = true;
            } else {
                ESP_LOGI(TAG, "GT911: конфиг в порядке, режим опроса координат активен");
            }
        }
    }

    // 5. Конфигурация Touch
    // ВАЖНО: rst_gpio_num = GPIO_NUM_NC — сброс с выбором адреса 0x5D мы уже
    // выполнили вручную выше. Если передать реальный RST-пин, драйвер gt911
    // при инициализации сам дёргает его по «упрощённой» процедуре, при которой
    // INT на момент подъёма RST находится в Hi-Z, GT911 залипает на адресе
    // 0x14 и NACK'ает чтение конфига.
    // ВАЖНО: int_gpio_num ОБЯЗАТЕЛЬНО должен быть реальным пином (TOUCH_INT_GPIO)!
    // Алгоритм esp_lcd_touch_read_data() в обход прерываний работает так:
    //   1) переводит INT в output-low на ~1 мс («синхронизация» с чипом);
    //   2) возвращает INT в input;
    //   3) читает регистр 0x814E. GT911 после такого импульса на INT выставляет
    //      координаты в буфер и ставит 0x814E = 0x80|n. Если же INT = GPIO_NUM_NC,
    //      шага 1 нет, чип «спит», 0x814E всегда 0 — инициализация проходит,
    //      но тач никогда не отрабатывает (наш предыдущий случай).
    esp_lcd_touch_config_t tp_cfg = {};
    tp_cfg.x_max = LCD_H_RES;
    tp_cfg.y_max = LCD_V_RES;
    tp_cfg.rst_gpio_num = GPIO_NUM_NC;          // сброс уже выполнен вручную выше
    tp_cfg.int_gpio_num = TOUCH_INT_GPIO;       // нужен для read_data()!
    // После сброса INT удерживается pull-up'ом в HIGH (адрес 0x5D выбран).
    // В рабочем режиме GT9xx в режиме опроса держит INT высоко между событиями
    // и опускает его на импульс при появлении касания. Драйвер gt911 использует
    // этот пин именно для строба read_data() (output-low -> input), поэтому
    // уровень активности указываем HIGH (как в эталонных конфигах espressif).
    tp_cfg.levels.reset = 0;                    // active low (RST)
    tp_cfg.levels.interrupt = 1;                // active high (INT idle high)
    tp_cfg.flags.swap_xy = 0;
    tp_cfg.flags.mirror_x = 0;
    tp_cfg.flags.mirror_y = 0;

    esp_err_t err = esp_lcd_touch_new_i2c_gt911(tp_io, &tp_cfg, &touch_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Touch init failed: %s (0x%x). Проверьте питание тач-части, подтяжки SDA/SCL и переподключение FPC-шлейфа.",
                 esp_err_to_name(err), err);
        return false;
    }

    // Если конфиг был перезаписан — чип применит его только после
    // программной перезагрузки (запись 0x00 в регистр 0x804C).
    if (gt911_cfg_rewritten) {
        uint8_t reset_cmd = 0x00;
        esp_lcd_panel_io_tx_param(tp_io, 0x804C, &reset_cmd, 1); // soft-reset GT911
        ESP_LOGI(TAG, "GT911: программная перезагрузка после записи конфига");
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    // Диагностика линии INT + строб в обход драйвера.
    // В режиме опроса (Config1 bit7=0) GT911 держит INT HIGH между событиями;
    // импульс «output-low -> input» заставляет чип выставить 0x814E = 0x80|n.
    int int_lvl_idle = gpio_get_level(TOUCH_INT_GPIO);
    gpio_set_direction(TOUCH_INT_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_level(TOUCH_INT_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(1));
    gpio_config_t int_restore = {};
    int_restore.pin_bit_mask = BIT64(TOUCH_INT_GPIO);
    int_restore.mode = GPIO_MODE_INPUT;
    int_restore.pull_up_en = GPIO_PULLUP_ENABLE;
    gpio_config(&int_restore);
    vTaskDelay(pdMS_TO_TICKS(5));

    uint8_t status = 0xFF;
    esp_err_t st_err = esp_lcd_panel_io_rx_param(tp_io, 0x814E, &status, 1);
    int int_lvl_after = gpio_get_level(TOUCH_INT_GPIO);
    ESP_LOGI(TAG, "GT911 probe: INT idle=%d after_strobe=%d, 0x814E=%s0x%02X",
             int_lvl_idle, int_lvl_after, st_err == ESP_OK ? "" : "ERR ", status);
    if (st_err == ESP_OK && status == 0x00) {
        ESP_LOGW(TAG, "GT911: 0x814E=0x00. Сейчас коснитесь экрана (5 секунд)...");
        for (int i = 0; i < 50; i++) {
            vTaskDelay(pdMS_TO_TICKS(100));
            uint8_t s2 = 0xFF;
            if (esp_lcd_panel_io_rx_param(tp_io, 0x814E, &s2, 1) == ESP_OK && s2 != 0x00) {
                ESP_LOGI(TAG, "GT911: КАСАНИЕ ВИДНО! 0x814E=0x%02X (cnt=%d)", s2, s2 & 0x0F);
                break;
            }
        }
    }
    ESP_LOGI(TAG, "Тачскрин успешно инициализирован.");
    return true;
}

bool ST7701_MPI::read_touch(esp_lcd_touch_point_data_t *points, uint8_t max_points, uint8_t *out_count)
{
    if (!touch_handle) return false;

    // Строб по INT + чтение буфера координат штатными средствами драйвера
    esp_lcd_touch_read_data(touch_handle);
    esp_err_t err = esp_lcd_touch_get_data(touch_handle, points, out_count, max_points);
    if (err != ESP_OK || !out_count) return false;
    return *out_count > 0;
}

void ST7701_MPI::test_fill(){
    ESP_LOGI(TAG, "STEP 6: framebuffer + msync");
    const uint8_t bpp = bytes_per_pixel();   // 2 для RGB565, 3 для RGB666/RGB888
    void *fb = NULL;
    ESP_ERROR_CHECK(esp_lcd_dpi_panel_get_frame_buffer(panel_handle, 1, &fb));

    for (int y = 0; y < LCD_V_RES; y++) {
        uint8_t r, g, b;
        switch ((y / 100) % 8) {
            case 0: r=255; g=0;   b=0;   break;  // красный
            case 1: r=0;   g=255; b=0;   break;  // зелёный
            case 2: r=0;   g=0;   b=255; break;  // синий
            case 3: r=255; g=255; b=0;   break;  // жёлтый
            case 4: r=255; g=0;   b=255; break;  // пурпурный
            case 5: r=0;   g=255; b=255; break;  // голубой
            case 6: r=255; g=255; b=255; break;  // белый
            default:r=0;   g=0;   b=0;   break;  // чёрный
        }
        uint8_t *row = (uint8_t *)fb + (size_t)y * LCD_H_RES * bpp;
        if (bpp == 2) {
            // RGB565: (R>>3)<<11 | (G>>2)<<5 | (B>>3), little-endian в памяти
            uint16_t c565 = ((uint16_t)(r >> 3) << 11) | ((uint16_t)(g >> 2) << 5) | (uint16_t)(b >> 3);
            uint16_t *row16 = (uint16_t *)row;
            for (int x = 0; x < LCD_H_RES; x++) row16[x] = c565;
        } else {
            // RGB888/RGB666: байты R, G, B подряд (младшие биты при 666 отбрасываются панелью)
            for (int x = 0; x < LCD_H_RES; x++) {
                row[x * 3]     = r;
                row[x * 3 + 1] = g;
                row[x * 3 + 2] = b;
            }
        }
    }
    // CPU -> DMA: сбросить кэш в PSRAM. Без этого часть строк не доезжает!
    ESP_ERROR_CHECK(esp_cache_msync(fb, (size_t)LCD_H_RES * LCD_V_RES * bpp,
                                    ESP_CACHE_MSYNC_FLAG_DIR_C2M));
}