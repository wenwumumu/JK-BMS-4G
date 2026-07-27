#include "jk_bms_nimble_relay.h"

JkBmsNimbleRelay* JkBmsNimbleRelay::instance_ = nullptr;

class RelayServerCallbacks : public NimBLEServerCallbacks {
    void onConnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo) override {
        if (!JkBmsNimbleRelay::instance_) return;
        JkBmsNimbleRelay* relay = JkBmsNimbleRelay::instance_;

        std::string mac = connInfo.getAddress().toString();
        // 保存连接句柄，供外部读取RSSI
        relay->conn_handle_ = connInfo.getConnHandle();
        Serial.printf("[Relay] Phone connecting: %s (handle=%d)\n", mac.c_str(), connInfo.getConnHandle());

        // ★ 白名单检查
        if (relay->whitelist_enabled_) {
            if (!relay->is_in_whitelist(mac)) {
                // 自动学习模式：第一个连接的设备自动加入白名单
                if (relay->auto_learn_ && relay->whitelist_.empty()) {
                    relay->add_to_whitelist(mac);
                    Serial.printf("[Relay] Auto-learn: added %s to whitelist\n", mac.c_str());
                    // ★ 自动学习完成后关闭学习功能
                    relay->auto_learn_ = false;
                    if (relay->autolearn_changed_callback_) {
                        relay->autolearn_changed_callback_(false);
                    }
                } else {
                    // 不在白名单，拒绝连接
                    Serial.printf("[Relay] REJECTED: %s not in whitelist\n", mac.c_str());
                    pServer->disconnect(connInfo.getConnHandle());
                    return;
                }
            }
        }

        relay->phone_connected_ = true;
        relay->cccd_enabled_ = false;
        relay->connected_mac_ = mac;
        Serial.printf("[Relay] Phone connected: %s\n", mac.c_str());

        if (relay->connect_callback_) {
            relay->connect_callback_(mac);
        }
    }

    void onDisconnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo, int reason) override {
        if (!JkBmsNimbleRelay::instance_) return;
        JkBmsNimbleRelay* relay = JkBmsNimbleRelay::instance_;

        std::string mac = connInfo.getAddress().toString();
        relay->phone_connected_ = false;
        relay->cccd_enabled_ = false;
        relay->connected_mac_.clear();
        relay->pending_data_.clear();
        relay->conn_handle_ = 0xFFFF;

        Serial.printf("[Relay] Phone disconnected: %s, reason=%d\n", mac.c_str(), reason);

        // 重启广播
        if (relay->p_adv_ && relay->running_) {
            relay->p_adv_->start();
            Serial.println("[Relay] Restarted advertising");
        }

        if (relay->disconnect_callback_) {
            relay->disconnect_callback_(mac);
        }
    }
};

class RelayCharCallbacks : public NimBLECharacteristicCallbacks {
    void onWrite(NimBLECharacteristic* pCharacteristic, NimBLEConnInfo& connInfo) override {
        if (!JkBmsNimbleRelay::instance_) return;
        JkBmsNimbleRelay* relay = JkBmsNimbleRelay::instance_;

        std::string value = pCharacteristic->getValue();
        Serial.printf("[Relay] Phone write: %d bytes\n", (int)value.length());

        if (value.length() > 0 && relay->write_callback_) {
            relay->write_callback_(reinterpret_cast<const uint8_t*>(value.data()), value.length());
        }
    }

    void onRead(NimBLECharacteristic* pCharacteristic, NimBLEConnInfo& connInfo) override {
        Serial.println("[Relay] Phone read");
    }

    void onSubscribe(NimBLECharacteristic* pCharacteristic, NimBLEConnInfo& connInfo, uint16_t subValue) override {
        if (!JkBmsNimbleRelay::instance_) return;
        JkBmsNimbleRelay* relay = JkBmsNimbleRelay::instance_;

        relay->cccd_enabled_ = (subValue & 0x0001) != 0;
        Serial.printf("[Relay] CCCD %s (subValue=0x%04X)\n",
                      relay->cccd_enabled_ ? "ENABLED" : "DISABLED", subValue);

        if (relay->cccd_enabled_ && !relay->pending_data_.empty()) {
            relay->p_char_->setValue(relay->pending_data_.data(), relay->pending_data_.size());
            relay->p_char_->notify();
            Serial.printf("[Relay] Pushed cached BMS data after CCCD enabled (%d bytes)\n",
                          (int)relay->pending_data_.size());
            relay->pending_data_.clear();
        }
    }

    void onStatus(NimBLECharacteristic* pCharacteristic, NimBLEConnInfo& connInfo, int code) override {
    }
};

class RelayDescriptorCallbacks : public NimBLEDescriptorCallbacks {
    void onWrite(NimBLEDescriptor* pDescriptor, NimBLEConnInfo& connInfo) override {
        Serial.printf("[Relay] Descriptor write: %s\n", pDescriptor->getUUID().toString().c_str());
    }

    void onRead(NimBLEDescriptor* pDescriptor, NimBLEConnInfo& connInfo) override {
        Serial.printf("[Relay] Descriptor read: %s\n", pDescriptor->getUUID().toString().c_str());
    }
};

JkBmsNimbleRelay::JkBmsNimbleRelay() {
    instance_ = this;
}

std::string JkBmsNimbleRelay::normalize_mac(const std::string& mac) {
    std::string result;
    for (char c : mac) {
        if (c >= '0' && c <= '9') result += c;
        else if (c >= 'a' && c <= 'f') result += c;
        else if (c >= 'A' && c <= 'F') result += (c - 'A' + 'a');
    }
    if (result.length() != 12) return "";
    std::string formatted;
    for (int i = 0; i < 12; i += 2) {
        if (i > 0) formatted += ':';
        formatted += result[i];
        formatted += result[i+1];
    }
    return formatted;
}

void JkBmsNimbleRelay::add_to_whitelist(const std::string& mac) {
    std::string norm = normalize_mac(mac);
    if (norm.empty()) return;
    for (const auto& m : whitelist_) {
        if (m == norm) return;
    }
    whitelist_.push_back(norm);
}

void JkBmsNimbleRelay::remove_from_whitelist(const std::string& mac) {
    std::string norm = normalize_mac(mac);
    if (norm.empty()) return;
    for (auto it = whitelist_.begin(); it != whitelist_.end(); ++it) {
        if (*it == norm) {
            whitelist_.erase(it);
            return;
        }
    }
}

void JkBmsNimbleRelay::clear_whitelist() {
    whitelist_.clear();
}

bool JkBmsNimbleRelay::is_in_whitelist(const std::string& mac) const {
    std::string norm = normalize_mac(mac);
    if (norm.empty()) return false;
    for (const auto& m : whitelist_) {
        if (m == norm) return true;
    }
    return false;
}

void JkBmsNimbleRelay::init() {
    if (p_server_) return;

    delay(50);

    p_server_ = NimBLEDevice::createServer();
    if (!p_server_) {
        Serial.println("[Relay] ERROR: createServer failed");
        return;
    }
    Serial.println("[Relay] Server created");

    p_server_->setCallbacks(new RelayServerCallbacks());

    p_service_ = p_server_->createService("FFE0");
    if (!p_service_) {
        Serial.println("[Relay] ERROR: createService failed");
        return;
    }
    Serial.println("[Relay] Service created");

    p_char_ = p_service_->createCharacteristic(
        "FFE1",
        NIMBLE_PROPERTY::READ |
        NIMBLE_PROPERTY::WRITE |
        NIMBLE_PROPERTY::WRITE_NR |
        NIMBLE_PROPERTY::NOTIFY
    );
    if (!p_char_) {
        Serial.println("[Relay] ERROR: createCharacteristic failed");
        return;
    }
    Serial.println("[Relay] Characteristic created");

    p_char_->setCallbacks(new RelayCharCallbacks());

    NimBLEDescriptor* p_ccc = p_char_->createDescriptor(
        "2902",
        NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE,
        2
    );
    p_ccc->setCallbacks(new RelayDescriptorCallbacks());
    uint8_t cccd_default[2] = {0x00, 0x00};
    p_ccc->setValue(cccd_default, 2);

    p_service_->start();
    Serial.println("[Relay] Service started");

    p_vendor_service_ = p_server_->createService("E07F");
    if (p_vendor_service_) {
        p_vendor_char_ = p_vendor_service_->createCharacteristic(
            "FFE2",
            NIMBLE_PROPERTY::READ
        );
        if (p_vendor_char_) {
            uint8_t ver_byte = 0x32;
            p_vendor_char_->setValue(&ver_byte, 1);
        }
        p_vendor_service_->start();
        Serial.println("[Relay] Vendor service (0xE07F) started");
    } else {
        Serial.println("[Relay] WARNING: create vendor service failed");
    }

    p_adv_ = NimBLEDevice::getAdvertising();
    if (!p_adv_) {
        Serial.println("[Relay] ERROR: getAdvertising failed");
        return;
    }
}

void JkBmsNimbleRelay::config_adv_data_() {
    if (!p_adv_) return;

    NimBLEAdvertisementData adv_data;
    adv_data.setFlags(0x06);

    std::vector<NimBLEUUID> uuids;
    uuids.push_back(NimBLEUUID("FFE0"));
    uuids.push_back(NimBLEUUID("E07F"));
    adv_data.setCompleteServices16(uuids);

    uint8_t manuf_data[12];
    manuf_data[0] = 0x65; manuf_data[1] = 0x0B;
    manuf_data[2] = 0x88; manuf_data[3] = 0xA0;
    manuf_data[4] = 0xC8; manuf_data[5] = 0x47;
    manuf_data[6] = 0x80; manuf_data[7] = 0x37;
    manuf_data[8] = 0x79; manuf_data[9] = 0x38;
    manuf_data[10] = 0x00; manuf_data[11] = 0x00;
    adv_data.setManufacturerData(std::string(reinterpret_cast<char*>(manuf_data), 12));

    adv_data.setShortName("JK");

    p_adv_->setAdvertisementData(adv_data);

    NimBLEAdvertisementData scan_rsp;
    scan_rsp.setName(device_name_);

    uint8_t svc_data[4];
    svc_data[0] = 0xE0; svc_data[1] = 0xFF;
    svc_data[2] = 0x01; svc_data[3] = 0x00;
    scan_rsp.setServiceData(NimBLEUUID("FFE0"), std::string(reinterpret_cast<char*>(svc_data) + 2, 2));

    p_adv_->setScanResponseData(scan_rsp);
}

void JkBmsNimbleRelay::begin(const std::string& device_name) {
    Serial.println("[Relay] begin() called");

    // ★ 防抖动：距离上次状态切换不足200ms则忽略，避免NimBLE内部状态竞争
    if (millis() - last_state_change_ < 200) {
        Serial.println("[Relay] begin() ignored: debounce (too soon after last state change)");
        return;
    }

    // 已经在运行则只更新设备名
    if (running_) {
        if (p_adv_ && device_name_ != device_name) {
            device_name_ = device_name;
            config_adv_data_();
            Serial.printf("[Relay] Already running, updated name: %s\n", device_name.c_str());
        } else {
            Serial.println("[Relay] Already running");
        }
        return;
    }

    phone_connected_ = false;
    cccd_enabled_ = false;
    connected_mac_.clear();

    device_name_ = device_name;

    if (!p_server_) {
        init();
        if (!p_server_) return;
    }

    config_adv_data_();

    p_adv_->start();

    running_ = true;
    last_state_change_ = millis();
    Serial.printf("[Relay] BLE GATT Server started, name: %s\n", device_name_.c_str());
    Serial.println("[Relay] Service: 0xFFE0, Char: 0xFFE1, Vendor: 0xE07F");
}

void JkBmsNimbleRelay::notify_bms_data(const uint8_t* data, uint16_t length) {
    if (!p_char_) return;
    if (!phone_connected_) return;

    if (cccd_enabled_) {
        p_char_->setValue(data, length);
        p_char_->notify();
    } else {
        pending_data_.assign(data, data + length);
    }
}

void JkBmsNimbleRelay::stop() {
    // ★ 防抖动：距离上次状态切换不足200ms则忽略
    if (millis() - last_state_change_ < 200) {
        Serial.println("[Relay] stop() ignored: debounce (too soon after last state change)");
        return;
    }

    if (!running_) {
        Serial.println("[Relay] Already stopped");
        return;
    }

    if (p_adv_) {
        p_adv_->stop();
        Serial.println("[Relay] Advertising stopped");
    }
    running_ = false;
    phone_connected_ = false;
    cccd_enabled_ = false;
    connected_mac_.clear();
    pending_data_.clear();
    last_state_change_ = millis();
    Serial.println("[Relay] BLE relay stopped");
}
