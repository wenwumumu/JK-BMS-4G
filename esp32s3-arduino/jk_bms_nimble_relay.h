#ifndef JK_BMS_NIMBLE_RELAY_H
#define JK_BMS_NIMBLE_RELAY_H

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <vector>
#include <functional>
#include <string>

class JkBmsNimbleRelay {
public:
    using WriteCallback = std::function<void(const uint8_t* data, uint16_t length)>;
    using ConnectCallback = std::function<void(const std::string& mac)>;
    using AutoLearnChangedCallback = std::function<void(bool enabled)>;

    JkBmsNimbleRelay();
    ~JkBmsNimbleRelay() = default;

    void init();
    void begin(const std::string& device_name);
    void stop();
    void notify_bms_data(const uint8_t* data, uint16_t length);
    void set_write_callback(WriteCallback cb) { write_callback_ = cb; }
    void set_connect_callback(ConnectCallback cb) { connect_callback_ = cb; }
    void set_disconnect_callback(ConnectCallback cb) { disconnect_callback_ = cb; }
    void set_autolearn_changed_callback(AutoLearnChangedCallback cb) { autolearn_changed_callback_ = cb; }

    bool is_phone_connected() const { return phone_connected_; }
    bool is_cccd_enabled() const { return cccd_enabled_; }
    bool is_running() const { return running_; }
    std::string get_connected_mac() const { return connected_mac_; }
    uint16_t get_conn_handle() const { return conn_handle_; }

    // ★ 白名单功能
    void set_whitelist_enabled(bool enabled) { whitelist_enabled_ = enabled; }
    bool is_whitelist_enabled() const { return whitelist_enabled_; }
    void add_to_whitelist(const std::string& mac);
    void remove_from_whitelist(const std::string& mac);
    void clear_whitelist();
    bool is_in_whitelist(const std::string& mac) const;
    const std::vector<std::string>& get_whitelist() const { return whitelist_; }
    void set_auto_learn(bool enabled) { auto_learn_ = enabled; }
    bool is_auto_learn() const { return auto_learn_; }

private:
    static JkBmsNimbleRelay* instance_;

    NimBLEServer* p_server_{nullptr};
    NimBLEService* p_service_{nullptr};
    NimBLECharacteristic* p_char_{nullptr};
    NimBLEService* p_vendor_service_{nullptr};
    NimBLECharacteristic* p_vendor_char_{nullptr};
    NimBLEAdvertising* p_adv_{nullptr};

    bool running_{false};
    bool phone_connected_{false};
    bool cccd_enabled_{false};
    std::string connected_mac_;
    uint16_t conn_handle_{0xFFFF};
    unsigned long last_state_change_{0};

    WriteCallback write_callback_{nullptr};
    ConnectCallback connect_callback_{nullptr};
    ConnectCallback disconnect_callback_{nullptr};
    AutoLearnChangedCallback autolearn_changed_callback_{nullptr};
    std::string device_name_;

    // ★ 白名单
    bool whitelist_enabled_{false};
    bool auto_learn_{false};
    std::vector<std::string> whitelist_;

    // ★ CCCD 启用前缓存最后一帧 BMS 数据
    std::vector<uint8_t> pending_data_;

    static std::string normalize_mac(const std::string& mac);
    void config_adv_data_();

    friend class RelayServerCallbacks;
    friend class RelayCharCallbacks;
    friend class RelayDescriptorCallbacks;
};

#endif
