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

// If both classes live in the project — move SensorVal into a shared header.
/// One sensor reading parsed from a broker JSON reply: [value, timestamp].
struct SensorVal {
    bool        success   = false;
    std::string value;
    long long   timestamp = 0;
};

/**
 * TCP client for the line-based broker protocol, running over Wi-Fi on
 * ESP32-P4 (esp_wifi_remote / esp_hosted RPC to the C6 coprocessor).
 *
 * Provides:
 *  - begin()/connect(): bring up the SDIO transport and the STA link;
 *  - sendMsg(): request/response exchange over a short-lived socket;
 *  - subscribe(): persistent connection receiving "upd/device/sensor/value"
 *    push lines in a dedicated FreeRTOS task;
 *  - getSensorValue(): helper parsing {"sensor": [value, timestamp]} JSON.
 *
 * Wi-Fi state is guarded by a recursive mutex; the subscription socket is
 * owned exclusively by the subscribe task.
 */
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

    // Bring up the SDIO transport and the driver WITHOUT waiting for an IP.
    // Call before camera and SD init: the transport consumes internal DMA RAM.
    bool begin();

    /// Waits for the Wi-Fi link (and IP) up to timeout_ms.
    bool connect(uint32_t timeout_ms = 30000);
    /// Drops the link and stops auto-reconnect.
    void disconnect();
    bool isConnected() const { return link_up_.load(); }

    /// Opens a blocking TCP socket to the broker (non-blocking connect + select).
    int  getSocket(uint32_t connect_timeout_ms = 5000);
    /// Sends a request and reads the reply until EOF; retries on failure.
    /// Returns the reply length in out_buf, or -1 on error.
    int  sendMsg(const std::string& msg, char* out_buf, size_t out_buf_size,
                 int max_retries = 5);

    /// Subscribes to a topic; updates arrive via callback in the broker_sub task.
    bool subscribe(const std::string& topic, UpdateCallback callback,
                   uint32_t task_stack_size = 8192,
                   UBaseType_t task_priority = 5);
    /// Stops the subscription task and closes its socket.
    void unsubscribe();
    bool isSubscribed() const { return sub_active_.load(); }

    std::string currentIP() const;
    std::string serverIP()  const;
    void        setServerIP(const std::string& ip);   // when the broker is not the gateway

    /// Extracts [value, timestamp] for a sensor from a broker JSON reply.
    static SensorVal getSensorValue(const char* json, const char* sensor,
                                    const char* category = nullptr);

private:
    bool initWifi();          // call under wifi_mutex_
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

    // --- subscription ---
    std::atomic<bool>        sub_running_{false};
    std::atomic<bool>        sub_active_{false};
    std::atomic<bool>        sub_task_done_{true};
    std::atomic<int>         sub_sock_{-1};
    std::mutex               sub_mutex_;
    std::vector<std::string> sub_topics_;
    UpdateCallback           sub_callback_;

    static constexpr int kFailAfterRetries = 5;
};
