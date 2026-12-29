#pragma once

#include "esp_err.h"

/** @brief 安装 USB Host 库（内部 PHY，占用 GPIO19/20）并启动事件处理任务 */
esp_err_t usb_host_port_install(void);
