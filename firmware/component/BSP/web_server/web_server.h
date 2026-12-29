#pragma once

#include "esp_err.h"

/** @brief 启动网页服务：GET / 返回观看页面，GET /stream 推送 MJPEG（支持手机/电脑多客户端） */
esp_err_t web_server_start(void);
