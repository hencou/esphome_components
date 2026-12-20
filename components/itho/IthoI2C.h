#pragma once

#include <driver/i2c_master.h>
#include <driver/i2c_slave.h>
#include <esp_err.h>
#include "SystemConfig.h"

#define I2C_MASTER_FREQ_HZ 100000
#define I2C_MASTER_SCL_WAIT_US 13000

#define I2C_SLAVE_RX_BUF_LEN 512
#define I2C_SLAVE_TX_BUF_LEN 32
#define I2C_SLAVE_ADDRESS 0x40
#define I2C_BUS_IDLE_TIMEOUT_MS 1000

namespace esphome
{
    namespace itho
    {
        class IthoI2C
        {
        public:
            IthoI2C(SystemConfig *systemConfig);

            bool i2c_wait_for_idle();
            int i2c_clear_bus();

            bool i2c_master_init();
            void i2c_master_deinit();
            esp_err_t i2c_master_send(const char *buf, uint32_t len);
            esp_err_t i2c_master_send_command(uint8_t addr, const uint8_t *cmd, uint32_t len);
            esp_err_t i2c_master_read_slave(uint8_t addr, uint8_t *data_rd, size_t size);

            bool i2c_slave_init();
            void i2c_slave_deinit();
            size_t i2c_slave_receive(uint8_t i2c_receive_buf[]);

        private:
            SystemConfig *systemConfig;
            i2c_master_bus_handle_t master_bus_{nullptr};
            i2c_slave_dev_handle_t slave_dev_{nullptr};
        };
    }
}
