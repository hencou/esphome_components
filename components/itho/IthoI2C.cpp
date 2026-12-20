#include <cstring>
#include <driver/gpio.h>
#include <esp_attr.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#include "IthoI2C.h"

namespace esphome
{
  namespace itho
  {
    static const char *const TAG = "itho.i2c";

    namespace
    {
      struct SlaveRxContext
      {
        uint8_t *buf;
        size_t capacity;
        volatile size_t len;
        SemaphoreHandle_t sem;
      };

      bool IRAM_ATTR on_slave_receive(i2c_slave_dev_handle_t /*i2c_slave*/,
                                      const i2c_slave_rx_done_event_data_t *evt_data,
                                      void *arg)
      {
        auto *ctx = static_cast<SlaveRxContext *>(arg);
        if (evt_data != nullptr && evt_data->buffer != nullptr && evt_data->length > 0)
        {
          size_t current = ctx->len;
          size_t space = (current < ctx->capacity) ? (ctx->capacity - current) : 0;
          size_t copy_len = evt_data->length < space ? evt_data->length : space;
          if (copy_len > 0)
          {
            memcpy(ctx->buf + current, evt_data->buffer, copy_len);
            ctx->len = current + copy_len;
          }
        }
        BaseType_t high_task_wakeup = pdFALSE;
        xSemaphoreGiveFromISR(ctx->sem, &high_task_wakeup);
        return high_task_wakeup == pdTRUE;
      }
    } // namespace

    IthoI2C::IthoI2C(SystemConfig *systemConfig) : systemConfig(systemConfig) {}

    bool IthoI2C::i2c_wait_for_idle()
    {
      const gpio_num_t scl = (gpio_num_t)systemConfig->getI2C_SCL_Pin();
      for (uint32_t waited = 0; waited < I2C_BUS_IDLE_TIMEOUT_MS; waited += 10)
      {
        if (gpio_get_level(scl) != 0)
        {
          return true;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
      }

      const int result = i2c_clear_bus();
      if (result == 0)
      {
        ESP_LOGW(TAG, "I2C bus was stuck, recovered by clearing it");
        return true;
      }
      ESP_LOGE(TAG, "I2C bus is stuck and could not be cleared (reason %d)", result);
      return false;
    }

    int IthoI2C::i2c_clear_bus()
    {
      const gpio_num_t sda = (gpio_num_t)systemConfig->getI2C_SDA_Pin();
      const gpio_num_t scl = (gpio_num_t)systemConfig->getI2C_SCL_Pin();

      gpio_config_t conf = {};
      conf.pin_bit_mask = (1ULL << sda) | (1ULL << scl);
      conf.mode = GPIO_MODE_INPUT_OUTPUT_OD;
      conf.pull_up_en = GPIO_PULLUP_ENABLE;
      conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
      conf.intr_type = GPIO_INTR_DISABLE;
      gpio_config(&conf);
      gpio_set_level(sda, 1);
      gpio_set_level(scl, 1);
      delayMicroseconds(10);

      if (gpio_get_level(scl) == 0)
      {
        return 1; // SCL is held low by another device, nothing we can do
      }

      // clock the bus until the slave releases SDA, then send a stop condition
      for (int pulses = 0; pulses < 20 && gpio_get_level(sda) == 0; pulses++)
      {
        gpio_set_level(scl, 0);
        delayMicroseconds(10);
        gpio_set_level(scl, 1);
        delayMicroseconds(10);
        if (gpio_get_level(scl) == 0)
        {
          return 2; // slave keeps stretching the clock
        }
      }
      if (gpio_get_level(sda) == 0)
      {
        return 3; // SDA still held low
      }

      gpio_set_level(sda, 0);
      delayMicroseconds(10);
      gpio_set_level(sda, 1);
      delayMicroseconds(10);

      return 0;
    }

    bool IthoI2C::i2c_master_init()
    {
      if (!i2c_wait_for_idle())
      {
        return false;
      }

      i2c_master_bus_config_t bus_cfg = {};
      bus_cfg.i2c_port = -1;
      bus_cfg.sda_io_num = (gpio_num_t)systemConfig->getI2C_SDA_Pin();
      bus_cfg.scl_io_num = (gpio_num_t)systemConfig->getI2C_SCL_Pin();
      bus_cfg.clk_source = I2C_CLK_SRC_DEFAULT;
      bus_cfg.glitch_ignore_cnt = 7;
      bus_cfg.flags.enable_internal_pullup = false;

      esp_err_t rc = i2c_new_master_bus(&bus_cfg, &this->master_bus_);
      if (rc != ESP_OK)
      {
        this->master_bus_ = nullptr;
        ESP_LOGE(TAG, "I2C master init failed: %s", esp_err_to_name(rc));
        return false;
      }
      return true;
    }

    void IthoI2C::i2c_master_deinit()
    {
      if (this->master_bus_ != nullptr)
      {
        i2c_del_master_bus(this->master_bus_);
        this->master_bus_ = nullptr;
      }
    }

    bool IthoI2C::i2c_slave_init()
    {
      if (!i2c_wait_for_idle())
      {
        return false;
      }

      i2c_slave_config_t slave_cfg = {};
      slave_cfg.i2c_port = -1;
      slave_cfg.sda_io_num = (gpio_num_t)systemConfig->getI2C_SDA_Pin();
      slave_cfg.scl_io_num = (gpio_num_t)systemConfig->getI2C_SCL_Pin();
      slave_cfg.clk_source = I2C_CLK_SRC_DEFAULT;
      slave_cfg.send_buf_depth = I2C_SLAVE_TX_BUF_LEN;
      slave_cfg.receive_buf_depth = I2C_SLAVE_RX_BUF_LEN;
      slave_cfg.slave_addr = I2C_SLAVE_ADDRESS;
      slave_cfg.addr_bit_len = I2C_ADDR_BIT_LEN_7;
      slave_cfg.flags.enable_internal_pullup = false;

      esp_err_t rc = i2c_new_slave_device(&slave_cfg, &this->slave_dev_);
      if (rc != ESP_OK)
      {
        this->slave_dev_ = nullptr;
        ESP_LOGE(TAG, "I2C slave init failed: %s", esp_err_to_name(rc));
        return false;
      }
      return true;
    }

    void IthoI2C::i2c_slave_deinit()
    {
      if (this->slave_dev_ != nullptr)
      {
        i2c_del_slave_device(this->slave_dev_);
        this->slave_dev_ = nullptr;
      }
    }

    esp_err_t IthoI2C::i2c_master_send(const char *buf, uint32_t len)
    {
      if (buf == nullptr || len < 2)
      {
        return ESP_ERR_INVALID_ARG;
      }
      const uint8_t addr = static_cast<uint8_t>(buf[0]) >> 1;
      return i2c_master_send_command(addr, reinterpret_cast<const uint8_t *>(buf + 1), len - 1);
    }

    esp_err_t IthoI2C::i2c_master_send_command(uint8_t addr, const uint8_t *cmd, uint32_t len)
    {
      if (!i2c_master_init())
      {
        return ESP_ERR_INVALID_STATE;
      }

      i2c_device_config_t dev_cfg = {};
      dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
      dev_cfg.device_address = addr;
      dev_cfg.scl_speed_hz = I2C_MASTER_FREQ_HZ;
      dev_cfg.scl_wait_us = I2C_MASTER_SCL_WAIT_US;

      i2c_master_dev_handle_t dev = nullptr;
      esp_err_t rc = i2c_master_bus_add_device(this->master_bus_, &dev_cfg, &dev);
      if (rc == ESP_OK)
      {
        rc = i2c_master_transmit(dev, cmd, len, 200);
        i2c_master_bus_rm_device(dev);
      }

      i2c_master_deinit();
      return rc;
    }

    esp_err_t IthoI2C::i2c_master_read_slave(uint8_t addr, uint8_t *data_rd, size_t size)
    {
      if (!i2c_master_init())
      {
        return ESP_ERR_INVALID_STATE;
      }

      i2c_device_config_t dev_cfg = {};
      dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
      dev_cfg.device_address = addr;
      dev_cfg.scl_speed_hz = I2C_MASTER_FREQ_HZ;
      dev_cfg.scl_wait_us = I2C_MASTER_SCL_WAIT_US;

      i2c_master_dev_handle_t dev = nullptr;
      esp_err_t rc = i2c_master_bus_add_device(this->master_bus_, &dev_cfg, &dev);
      if (rc == ESP_OK)
      {
        rc = i2c_master_receive(dev, data_rd, size, 2000);
        i2c_master_bus_rm_device(dev);
      }

      i2c_master_deinit();
      return rc;
    }

    size_t IthoI2C::i2c_slave_receive(uint8_t i2c_receive_buf[])
    {
      if (!i2c_slave_init())
      {
        return 0;
      }

      uint8_t i2cbuf[I2C_SLAVE_RX_BUF_LEN];
      i2cbuf[0] = I2C_SLAVE_ADDRESS << 1;

      StaticSemaphore_t sem_buf;
      SemaphoreHandle_t sem = xSemaphoreCreateBinaryStatic(&sem_buf);
      SlaveRxContext ctx = {i2cbuf, sizeof(i2cbuf), 1, sem};

      i2c_slave_event_callbacks_t cbs = {};
      cbs.on_receive = on_slave_receive;

      esp_err_t rc = i2c_slave_register_event_callbacks(this->slave_dev_, &cbs, &ctx);
      if (rc != ESP_OK)
      {
        ESP_LOGE(TAG, "I2C slave callback registration failed: %s", esp_err_to_name(rc));
        i2c_slave_deinit();
        return 0;
      }

      while (xSemaphoreTake(sem, pdMS_TO_TICKS(50)) == pdTRUE)
      {
      }

      // Remove the slave device before reading ctx.len so the ISR cannot fire anymore.
      i2c_slave_deinit();

      const size_t buflen = ctx.len;
      if (buflen > 1)
      {
        memcpy(i2c_receive_buf, i2cbuf, buflen);
      }
      return buflen;
    }

  }
}
