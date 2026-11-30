// main/net/BrokerClientP4.h
#pragma once

#include <string>
#include <vector>
#include <functional>
#include <atomic>
#include <mutex>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_wifi_remote.h"
#include "esp_event.h"
#include "esp_netif.h"

// Если в проекте живут оба класса — вынеси SensorVal в общий заголовок.
struct SensorVal {
    bool        success   = false;
    std::string value;
    long long   timestamp = 0;
};

class BrokerClientP4 {
public:
    static constexpr int DEBUG_MODE = 0;

    using UpdateCallback = std::function<void(const std::string& device,
                                              const std::string& sensor,
                                              const std::string& value)>;

    BrokerClientP4();
    ~BrokerClientP4();
    BrokerClientP4(const BrokerClientP4&)            = delete;
    BrokerClientP4& operator=(const BrokerClientP4&) = delete;

    // Поднять SDIO-транспорт и драйвер, НЕ дожидаясь IP.
    // Зови до инициализации камеры и SD: транспорт берёт внутреннюю DMA-RAM.
    bool begin();

    bool connect(uint32_t timeout_ms = 30000);
    void disconnect();
    bool isConnected() const { return link_up_.load(); }

    int  getSocket(uint32_t connect_timeout_ms = 5000);
    int  sendMsg(const std::string& msg, char* out_buf, size_t out_buf_size,
                 int max_retries = 5);

    bool subscribe(const std::string& topic, UpdateCallback callback,
                   uint32_t task_stack_size = 8192,
                   UBaseType_t task_priority = 5);
    void unsubscribe();
    bool isSubscribed() const { return sub_active_.load(); }

    std::string currentIP() const;
    std::string serverIP()  const;
    void        setServerIP(const std::string& ip);   // если брокер не шлюз

    static SensorVal getSensorValue(const char* json, const char* sensor,
                                    const char* category = nullptr);

private:
    bool initWifi();          // вызывать под wifi_mutex_
    void softCleanup();
    void updateIpInfo();

    static void        wifiEventHandler(void* arg, esp_event_base_t base,
                                        int32_t id, void* data);
    static const char* statusToStr(uint8_t reason);
    static void        subscribeTask(void* arg);
    static void        enableKeepalive(int sock);
    static bool        sendAll(int sock, const std::string& data);
    static std::string normalizeSubTopic(const std::string& topic);
    void               processSubLine(const std::string& line);

    // --- Wi-Fi / RPC ---
    mutable std::recursive_mutex  wifi_mutex_;
    esp_netif_t*                  station_netif_    = nullptr;
    EventGroupHandle_t            wifi_event_group_ = nullptr;
    esp_event_handler_instance_t  wifi_any_id_inst_ = nullptr;
    esp_event_handler_instance_t  ip_got_ip_inst_   = nullptr;
    std::atomic<bool>             driver_inited_{false};
    std::atomic<bool>             wifi_started_{false};
    std::atomic<bool>             initialized_{false};
    std::atomic<bool>             link_up_{false};
    std::atomic<bool>             want_link_{true};
    std::atomic<int>              retry_count_{0};
    std::string                   current_ip_;
    std::string                   server_ip_;

    // --- подписка ---
    std::atomic<bool>        sub_running_{false};
    std::atomic<bool>        sub_active_{false};
    std::atomic<bool>        sub_task_done_{true};
    std::atomic<int>         sub_sock_{-1};
    std::mutex               sub_mutex_;
    std::vector<std::string> sub_topics_;
    UpdateCallback           sub_callback_;

    static constexpr int kFailAfterRetries = 5;
};