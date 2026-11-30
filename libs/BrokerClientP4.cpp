// main/net/BrokerClientP4.cpp
#include "BrokerClientP4.h"
#include "Config.h"

#include <cerrno>
#include <cstring>
#include <cstdio>
#include <algorithm>

#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <unistd.h>

#include "cJSON.h"
#include "esp_log.h"
#include "nvs_flash.h"

static const char* TAG = "BrokerP4";

#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1

BrokerClientP4::BrokerClientP4() = default;

// main/net/BrokerClientP4.cpp — BrokerClientP4::~BrokerClientP4()
BrokerClientP4::~BrokerClientP4() {
    unsubscribe();
    softCleanup();
}

// main/net/BrokerClientP4.cpp — BrokerClientP4::begin()
bool BrokerClientP4::begin() {
    std::lock_guard<std::recursive_mutex> lock(wifi_mutex_);
    return initWifi();
}

// main/net/BrokerClientP4.cpp — BrokerClientP4::initWifi()
bool BrokerClientP4::initWifi() {
    std::lock_guard<std::recursive_mutex> lock(wifi_mutex_);
    if (initialized_.load()) return true;

    // NVS (erase and retry if the layout changed)
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        ret = nvs_flash_init();
    }
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "nvs: %s", esp_err_to_name(ret));
        return false;
    }

    // netif + default event loop + STA interface
    ret = esp_netif_init();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) return false;
    ret = esp_event_loop_create_default();
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) return false;

    if (!station_netif_) {
        station_netif_ = esp_netif_create_default_wifi_sta();
        if (!station_netif_) { ESP_LOGE(TAG, "netif sta"); return false; }
    }

    // Event group and handlers BEFORE esp_wifi_init/start, so STA_START is not lost
    if (!wifi_event_group_) {
        wifi_event_group_ = xEventGroupCreate();
        if (!wifi_event_group_) return false;
    }
    if (!wifi_any_id_inst_) {
        if (esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                &BrokerClientP4::wifiEventHandler, this, &wifi_any_id_inst_) != ESP_OK)
            return false;
    }
    if (!ip_got_ip_inst_) {
        if (esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                &BrokerClientP4::wifiEventHandler, this, &ip_got_ip_inst_) != ESP_OK)
            return false;
    }

    if (!driver_inited_.load()) {
        wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
        // On P4 this is RPC: C6 reset + RESET_DELAY_MS(1500) + SDIO handshake ~ 2..3 s.
        ret = esp_wifi_init(&cfg);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "esp_wifi_init: %s", esp_err_to_name(ret));
            return false;               // do NOT deinit — the transport stays alive
        }
        driver_inited_ = true;
    }

    esp_wifi_set_storage(WIFI_STORAGE_RAM);   // don't write credentials to NVS on the C6

    // STA configuration from Config.h
    wifi_config_t wc{};
    std::strncpy(reinterpret_cast<char*>(wc.sta.ssid),     AP_SSID,     sizeof(wc.sta.ssid) - 1);
    std::strncpy(reinterpret_cast<char*>(wc.sta.password), AP_PASSWORD, sizeof(wc.sta.password) - 1);
    wc.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    wc.sta.pmf_cfg.capable    = true;
    wc.sta.pmf_cfg.required   = false;
    wc.sta.scan_method        = WIFI_ALL_CHANNEL_SCAN;
    wc.sta.sort_method        = WIFI_CONNECT_AP_BY_SIGNAL;

    if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK ||
        esp_wifi_set_config(WIFI_IF_STA, &wc) != ESP_OK) {
        ESP_LOGE(TAG, "set_mode/set_config");
        return false;
    }

    if (!wifi_started_.load()) {
        ret = esp_wifi_start();          // STA_START -> esp_wifi_connect() in the handler
        if (ret != ESP_OK) { ESP_LOGE(TAG, "start: %s", esp_err_to_name(ret)); return false; }
        wifi_started_ = true;
    }

    esp_err_t ps = esp_wifi_set_ps(WIFI_PS_NONE);
    if (ps != ESP_OK) ESP_LOGW(TAG, "set_ps: %s", esp_err_to_name(ps));

    initialized_ = true;
    return true;
}

// main/net/BrokerClientP4.cpp — BrokerClientP4::softCleanup()
void BrokerClientP4::softCleanup() {
    std::lock_guard<std::recursive_mutex> lock(wifi_mutex_);
    want_link_ = false;
    if (wifi_started_.load()) esp_wifi_disconnect();
    link_up_ = false;
    // esp_wifi_stop/deinit, esp_netif_destroy_default_wifi, vEventGroupDelete
    // are intentionally NOT called: on P4 that tears down RPC+SDIO.
}

// main/net/BrokerClientP4.cpp — BrokerClientP4::wifiEventHandler()
void BrokerClientP4::wifiEventHandler(void* arg, esp_event_base_t base,
                                      int32_t id, void* data) {
    auto* self = static_cast<BrokerClientP4*>(arg);
    EventGroupHandle_t grp = self->wifi_event_group_;
    if (!grp) return;

    if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_STA_START:
            xEventGroupClearBits(grp, WIFI_FAIL_BIT);
            self->retry_count_ = 0;
            if (self->want_link_.load()) esp_wifi_connect();
            break;

        case WIFI_EVENT_STA_DISCONNECTED: {
            auto* e = static_cast<const wifi_event_sta_disconnected_t*>(data);
            self->link_up_ = false;
            xEventGroupClearBits(grp, WIFI_CONNECTED_BIT);
            const int n = ++self->retry_count_;
            if (DEBUG_MODE) ESP_LOGW(TAG, "[WiFi] disc %d (%s), retry %d",
                                     e->reason, statusToStr(e->reason), n);
            // FAIL_BIT makes connect() return quickly; retries keep going anyway
            if (n >= kFailAfterRetries) xEventGroupSetBits(grp, WIFI_FAIL_BIT);
            if (self->want_link_.load()) esp_wifi_connect();
            break;
        }
        default: break;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        auto* e = static_cast<const ip_event_got_ip_t*>(data);
        self->retry_count_ = 0;
        self->link_up_ = true;
        xEventGroupClearBits(grp, WIFI_FAIL_BIT);
        xEventGroupSetBits(grp, WIFI_CONNECTED_BIT);
        if (DEBUG_MODE) ESP_LOGI(TAG, "[WiFi] IP " IPSTR, IP2STR(&e->ip_info.ip));
    }
}

// main/net/BrokerClientP4.cpp — BrokerClientP4::updateIpInfo()
void BrokerClientP4::updateIpInfo() {
    std::lock_guard<std::recursive_mutex> lock(wifi_mutex_);
    if (!station_netif_) return;
    esp_netif_ip_info_t info{};
    if (esp_netif_get_ip_info(station_netif_, &info) != ESP_OK) return;

    char buf[16];
    std::snprintf(buf, sizeof(buf), IPSTR, IP2STR(&info.ip));
    current_ip_ = buf;
    if (server_ip_.empty()) {
        std::snprintf(buf, sizeof(buf), IPSTR, IP2STR(&info.gw));
        server_ip_ = buf;
    }
}

std::string BrokerClientP4::currentIP() const {
    std::lock_guard<std::recursive_mutex> l(wifi_mutex_); return current_ip_;
}
std::string BrokerClientP4::serverIP() const {
    std::lock_guard<std::recursive_mutex> l(wifi_mutex_); return server_ip_;
}
void BrokerClientP4::setServerIP(const std::string& ip) {
    std::lock_guard<std::recursive_mutex> l(wifi_mutex_); server_ip_ = ip;
}

// main/net/BrokerClientP4.cpp — BrokerClientP4::connect()
bool BrokerClientP4::connect(uint32_t timeout_ms) {
    EventGroupHandle_t grp = nullptr;
    {
        std::lock_guard<std::recursive_mutex> lock(wifi_mutex_);
        want_link_ = true;
        if (!initWifi()) return false;
        grp = wifi_event_group_;
        if (link_up_.load()) { updateIpInfo(); return true; }

        xEventGroupClearBits(grp, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT);
        retry_count_ = 0;
        esp_err_t e = esp_wifi_connect();   // STA_START may have fired already — CONN is normal
        if (e != ESP_OK && e != ESP_ERR_WIFI_CONN && DEBUG_MODE)
            ESP_LOGW(TAG, "esp_wifi_connect: %s", esp_err_to_name(e));
    }
    // Wait WITHOUT the mutex: otherwise sendMsg from the UI would block for the full 30 s
    EventBits_t bits = xEventGroupWaitBits(grp, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
                                           pdFALSE, pdFALSE, pdMS_TO_TICKS(timeout_ms));
    if (bits & WIFI_CONNECTED_BIT) { updateIpInfo(); return true; }
    if (DEBUG_MODE) ESP_LOGW(TAG, "[WiFi] connect fail/timeout");
    return false;                            // keep the link attempts running
}

// main/net/BrokerClientP4.cpp — BrokerClientP4::disconnect()
void BrokerClientP4::disconnect() {
    std::lock_guard<std::recursive_mutex> lock(wifi_mutex_);
    want_link_ = false;                      // otherwise the handler reconnects immediately
    if (wifi_started_.load()) esp_wifi_disconnect();
    link_up_ = false;
}

// main/net/BrokerClientP4.cpp — BrokerClientP4::getSocket()
int BrokerClientP4::getSocket(uint32_t connect_timeout_ms) {
    const std::string ip = serverIP();
    if (ip.empty()) { if (DEBUG_MODE) ESP_LOGE(TAG, "[Sock] no server IP"); return -1; }

    int sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock < 0) return -1;

    sockaddr_in dest{};
    dest.sin_family      = AF_INET;
    dest.sin_port        = htons(SOCKET_PORT);
    dest.sin_addr.s_addr = inet_addr(ip.c_str());

    // Non-blocking connect with a select() timeout
    const int flags = ::fcntl(sock, F_GETFL, 0);
    ::fcntl(sock, F_SETFL, flags | O_NONBLOCK);

    if (::connect(sock, reinterpret_cast<sockaddr*>(&dest), sizeof(dest)) < 0) {
        if (errno != EINPROGRESS) { ::close(sock); return -1; }
        fd_set wfds; FD_ZERO(&wfds); FD_SET(sock, &wfds);
        timeval tv{};
        tv.tv_sec  = connect_timeout_ms / 1000;
        tv.tv_usec = (connect_timeout_ms % 1000) * 1000;
        if (::select(sock + 1, nullptr, &wfds, nullptr, &tv) <= 0) { ::close(sock); return -1; }
        int soerr = 0; socklen_t len = sizeof(soerr);
        ::getsockopt(sock, SOL_SOCKET, SO_ERROR, &soerr, &len);
        if (soerr != 0) { ::close(sock); return -1; }
    }
    ::fcntl(sock, F_SETFL, flags);           // back to blocking mode
    return sock;
}

// main/net/BrokerClientP4.cpp — BrokerClientP4::sendAll()
bool BrokerClientP4::sendAll(int sock, const std::string& data) {
    size_t total = 0;
    while (total < data.size()) {
        ssize_t s = ::send(sock, data.data() + total, data.size() - total, 0);
        if (s <= 0) return false;
        total += static_cast<size_t>(s);
    }
    return true;
}

// main/net/BrokerClientP4.cpp — BrokerClientP4::sendMsg()
int BrokerClientP4::sendMsg(const std::string& msg, char* out_buf,
                            size_t out_buf_size, int max_retries) {
    if (!out_buf || out_buf_size == 0) return -1;
    out_buf[0] = '\0';

    for (int attempt = 0; attempt < max_retries; ++attempt) {
        // Make sure the Wi-Fi link is up, then open a fresh socket
        if (!connect()) { vTaskDelay(pdMS_TO_TICKS(1000)); continue; }

        int sock = getSocket();
        if (sock < 0) { vTaskDelay(pdMS_TO_TICKS(1000)); continue; }  // don't touch Wi-Fi

        timeval tv{}; tv.tv_sec = 5;
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        int nodelay = 1;
        setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

        // Send the request and read the reply until EOF or buffer full
        int result = -1;
        if (sendAll(sock, msg)) {
            size_t total = 0;
            const size_t cap = out_buf_size - 1;
            while (total < cap) {
                ssize_t r = ::recv(sock, out_buf + total, cap - total, 0);
                if (r > 0) { total += static_cast<size_t>(r); continue; }
                if (r == 0) result = static_cast<int>(total);   // EOF: reply complete
                break;
            }
            if (total == cap) result = static_cast<int>(total);
            out_buf[total] = '\0';
        }
        ::close(sock);
        if (result >= 0) return result;
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    return -1;
}

// main/net/BrokerClientP4.cpp — BrokerClientP4::enableKeepalive()
void BrokerClientP4::enableKeepalive(int sock) {
    int on = 1, idle = 15, intvl = 5, cnt = 3;
    setsockopt(sock, SOL_SOCKET,  SO_KEEPALIVE,  &on,    sizeof(on));
    setsockopt(sock, IPPROTO_TCP, TCP_KEEPIDLE,  &idle,  sizeof(idle));
    setsockopt(sock, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl));
    setsockopt(sock, IPPROTO_TCP, TCP_KEEPCNT,   &cnt,   sizeof(cnt));
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY,   &on,    sizeof(on));
    timeval inf{};                                   // 0 = wait indefinitely
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &inf, sizeof(inf));
    timeval snd{}; snd.tv_sec = 5;
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &snd, sizeof(snd));
}

// main/net/BrokerClientP4.cpp — BrokerClientP4::normalizeSubTopic()
std::string BrokerClientP4::normalizeSubTopic(const std::string& topic) {
    std::string clean = topic;
    while (!clean.empty() && (clean.front() == '/' || clean.front() == ' '))
        clean.erase(clean.begin());
    while (!clean.empty() && (clean.back() == '/' || clean.back() == ' ' ||
                              clean.back() == '\r' || clean.back() == '\n'))
        clean.pop_back();
    if (clean.empty() || clean == "*" || clean == "*/*") return "sub";
    if (clean == "sub" || clean.rfind("sub/", 0) == 0)   return clean;
    return "sub/" + clean;
}

// main/net/BrokerClientP4.cpp — BrokerClientP4::subscribe()
bool BrokerClientP4::subscribe(const std::string& topic, UpdateCallback callback,
                               uint32_t task_stack_size, UBaseType_t task_priority) {
    // Register the topic; if the task is already connected, send it right away
    const std::string norm = normalizeSubTopic(topic);
    {
        std::lock_guard<std::mutex> lock(sub_mutex_);
        if (callback) sub_callback_ = std::move(callback);
        if (std::find(sub_topics_.begin(), sub_topics_.end(), norm) == sub_topics_.end())
            sub_topics_.push_back(norm);
        const int s = sub_sock_.load();
        if (s >= 0) sendAll(s, norm + "\n");
    }
    if (sub_running_.load()) return true;

    // Start the persistent subscription task
    sub_running_   = true;
    sub_task_done_ = false;
    TaskHandle_t h = nullptr;
    if (xTaskCreate(&BrokerClientP4::subscribeTask, "broker_sub",
                    task_stack_size, this, task_priority, &h) != pdPASS) {
        sub_running_   = false;
        sub_task_done_ = true;
        ESP_LOGE(TAG, "[Sub] xTaskCreate failed (stack=%u)", static_cast<unsigned>(task_stack_size));
        return false;
    }
    return true;
}

// main/net/BrokerClientP4.cpp — BrokerClientP4::unsubscribe()
void BrokerClientP4::unsubscribe() {
    sub_running_ = false;
    sub_active_  = false;
    {
        std::lock_guard<std::mutex> lock(sub_mutex_);
        const int s = sub_sock_.load();
        if (s >= 0) ::shutdown(s, SHUT_RDWR);   // shutdown only: close() belongs to the owner
        sub_topics_.clear();
    }
    for (int i = 0; i < 100 && !sub_task_done_.load(); ++i)
        vTaskDelay(pdMS_TO_TICKS(50));          // up to 5 s
    if (!sub_task_done_.load()) ESP_LOGW(TAG, "[Sub] task still running after 5 s");
}

// main/net/BrokerClientP4.cpp — BrokerClientP4::processSubLine()
void BrokerClientP4::processSubLine(const std::string& line) {
    if (line == "sub:ok") {
        sub_active_ = true;
        if (DEBUG_MODE) ESP_LOGI(TAG, "[Sub] confirmed");
        return;
    }
    // Parse "upd/device/sensor/value" into callback arguments
    if (line.rfind("upd/", 0) != 0) return;
    const size_t p1 = line.find('/', 4);              if (p1 == std::string::npos) return;
    const size_t p2 = line.find('/', p1 + 1);         if (p2 == std::string::npos) return;

    const std::string device = line.substr(4, p1 - 4);
    const std::string sensor = line.substr(p1 + 1, p2 - p1 - 1);
    const std::string value  = line.substr(p2 + 1);

    UpdateCallback cb;
    { std::lock_guard<std::mutex> lock(sub_mutex_); cb = sub_callback_; }
    if (cb) cb(device, sensor, value);   // runs in the broker_sub task — don't block for long
}

// main/net/BrokerClientP4.cpp — BrokerClientP4::subscribeTask()
void BrokerClientP4::subscribeTask(void* arg) {
    auto* self = static_cast<BrokerClientP4*>(arg);
    std::string rx;
    char buf[256];

    while (self->sub_running_.load()) {
        // Connect and send all registered topics
        if (!self->connect()) { vTaskDelay(pdMS_TO_TICKS(2000)); continue; }
        int sock = self->getSocket();
        if (sock < 0)         { vTaskDelay(pdMS_TO_TICKS(2000)); continue; }
        enableKeepalive(sock);

        std::string payload;
        {
            std::lock_guard<std::mutex> lock(self->sub_mutex_);
            self->sub_sock_ = sock;
            for (const auto& t : self->sub_topics_) payload += t + "\n";
        }
        if (!payload.empty() && !sendAll(sock, payload)) {
            { std::lock_guard<std::mutex> lock(self->sub_mutex_);
              if (self->sub_sock_.load() == sock) self->sub_sock_ = -1; }
            ::close(sock);
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }

        // Receive loop: split the stream into lines and dispatch them
        rx.clear();
        while (self->sub_running_.load()) {
            ssize_t r = ::recv(sock, buf, sizeof(buf) - 1, 0);
            if (r <= 0) {
                if (self->sub_running_.load() && DEBUG_MODE)
                    ESP_LOGW(TAG, "[Sub] lost (r=%d errno=%d)", static_cast<int>(r), errno);
                break;
            }
            rx.append(buf, static_cast<size_t>(r));
            size_t pos;
            while ((pos = rx.find('\n')) != std::string::npos) {
                std::string line = rx.substr(0, pos);
                rx.erase(0, pos + 1);
                while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
                    line.pop_back();
                if (!line.empty()) self->processSubLine(line);
            }
            if (rx.size() > 8192) rx.clear();   // server sends garbage without '\n'
        }

        // Connection lost: clean up and retry after a pause
        self->sub_active_ = false;
        { std::lock_guard<std::mutex> lock(self->sub_mutex_);
          if (self->sub_sock_.load() == sock) self->sub_sock_ = -1; }
        ::close(sock);                          // the owner task always does the close
        if (self->sub_running_.load()) vTaskDelay(pdMS_TO_TICKS(2000));
    }

    if (DEBUG_MODE) ESP_LOGI(TAG, "[Sub] exit, stack hwm=%u",
                             static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
    self->sub_task_done_ = true;
    vTaskDelete(nullptr);
}

// main/net/BrokerClientP4.cpp — BrokerClientP4::statusToStr()
const char* BrokerClientP4::statusToStr(uint8_t reason) {
    switch (reason) {
    case WIFI_REASON_AUTH_EXPIRE:       return "AUTH EXPIRE";
    case WIFI_REASON_AUTH_FAIL:         return "WRONG PASSWORD / AUTH FAIL";
    case WIFI_REASON_NO_AP_FOUND:       return "NETWORK NOT FOUND";
    case WIFI_REASON_ASSOC_FAIL:        return "ASSOC FAIL";
    case WIFI_REASON_HANDSHAKE_TIMEOUT: return "HANDSHAKE TIMEOUT";
    case WIFI_REASON_BEACON_TIMEOUT:    return "BEACON TIMEOUT";
    case WIFI_REASON_CONNECTION_FAIL:   return "CONNECT FAIL";
    default:                            return "UNKNOWN";
    }
}

// main/net/BrokerClientP4.cpp — BrokerClientP4::getSensorValue()
SensorVal BrokerClientP4::getSensorValue(const char* json, const char* sensor,
                                         const char* category) {
    SensorVal result;
    if (!json || !sensor || sensor[0] == '\0') return result;

    cJSON* root = cJSON_Parse(json);
    if (!root) return result;

    // Optionally descend into a category object first
    const cJSON* obj = root;
    if (category && category[0] != '\0')
        obj = cJSON_GetObjectItemCaseSensitive(root, category);

    // Expected shape: "sensor": [value(string), timestamp(number)]
    if (cJSON_IsObject(obj)) {
        const cJSON* arr = cJSON_GetObjectItemCaseSensitive(obj, sensor);
        if (cJSON_IsArray(arr) && cJSON_GetArraySize(arr) >= 2) {
            const cJSON* val = cJSON_GetArrayItem(arr, 0);
            const cJSON* ts  = cJSON_GetArrayItem(arr, 1);
            if (cJSON_IsString(val) && cJSON_IsNumber(ts)) {
                result.value     = val->valuestring;
                result.timestamp = static_cast<long long>(ts->valuedouble);
                result.success   = true;
            }
        }
    }
    cJSON_Delete(root);
    return result;
}
