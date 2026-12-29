#pragma once

#include "esp_err.h"

/** @brief 启动 WiFi：配置了 STA 则连路由器，否则开热点；成功后在日志打印访问地址 */
esp_err_t wifi_link_start(void);
