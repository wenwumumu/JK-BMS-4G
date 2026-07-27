#include <Arduino.h>
#include <NimBLEDevice.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <esp_wifi.h>
#include <math.h>
#include <vector>
#include "jk_bms_nimble_relay.h"
#include "web_manager.h"

// ============================================================
//  WiFi 配置（根据你的网络修改）
// ============================================================
const char* DEFAULT_SSID = "JKBMS";
const char* DEFAULT_PASSWORD = "12345678";

WebServer server(80);
Preferences prefs;

String apSSID = DEFAULT_SSID;
String apPassword = DEFAULT_PASSWORD;
bool apPasswordChanged = false;



ConnState connState = STATE_IDLE;
// [fix] 返回 const char* 而非 String，每秒 /status 轮询零堆分配
const char* stateStr() {
  switch (connState) {
    case STATE_IDLE:         return "idle";
    case STATE_SCANNING:     return "scanning";
    case STATE_CONNECTING:   return "connecting";
    case STATE_CONNECTED:    return "connected";
    case STATE_DISCONNECTED: return "disconnected";
    default:                 return "unknown";
  }
}

// ============================================================
//  原始帧缓存（用于转发给网页解析）
// ============================================================
static uint8_t  lastRawFrame[300];
static uint16_t lastRawFrameLen = 0;

// ============================================================
//  BMS 开关状态（从02帧解析）
// ============================================================
bool bmsChargeOn    = false;
bool bmsDischargeOn = false;
bool bmsBalanceOn   = false;
bool bmsSwitchValid = false;
float bmsCurrent    = 0.0;
bool bmsDataValid   = false;

// BMS 电池数据（从0x02帧解析，参考 bms-parser.js）
float bmsCellMax     = 0.0;  // 最高单体电压
float bmsCellMin     = 0.0;  // 最低单体电压
float bmsCellAvg     = 0.0;  // 平均电压
float bmsCellDelta   = 0.0;  // 单体压差
float bmsTotalVoltage = 0.0; // 总电压
uint8_t bmsSoc       = 0;    // 剩余电量百分比
float bmsTemp1       = 0.0;  // 温度探头1
float bmsTemp2       = 0.0;  // 温度探头2
float bmsMosTemp     = 0.0;  // MOS管温度
float bmsCapNominal  = 0.0;  // 标称总电量(Ah)
bool  bmsCapNominalFrom01 = false;  // 0x01帧已提供有效额定容量
String bmsDevicePwd  = "";   // 设备密码
String bmsSetupPwd   = "";   // 设置密码
float bmsCellVoltages[32] = {0};  // 32个单体电压 (V)
uint8_t bmsCellCount = 0;         // 有效电芯数量

// 原始帧解析使能：仅在手机连接 WiFi 热点时解析，降低 CPU 占用
bool bmsParsingEnabled = false;

// ============================================================
//  BLE 全局变量
// ============================================================
std::string targetMAC = "";

NimBLEScan*                   pScan     = nullptr;
NimBLERemoteCharacteristic*   pChr      = nullptr;
const NimBLEAdvertisedDevice* advDevice = nullptr;

bool     doConnect      = false;
bool     connected      = false;
bool     wantConnection = false;
uint32_t lastNotifyTime = 0;
unsigned long lastScanTime = 0;
unsigned long disconnectTime = 0;  // ← 添加：记录断开时间
bool     isManualDisconnect = false; // ← 添加：标记是否手动断开
unsigned long bleConnectedSince = 0;   // ★ BLE连接建立的时间戳（用于WiFi自动关闭）
bool     wifiOff             = false;  // ★ WiFi是否已被自动关闭
int      bmsRssi             = 0;     // BLE Client连接BMS的RSSI信号强度
int      relayRssi           = 0;     // 中继Server被手机连接的RSSI信号强度

// ============================================================
//  BLE 中继服务器（将BMS数据中继给手机App）
// ============================================================
JkBmsNimbleRelay bmsRelay;
bool relayEnabled = false;
unsigned long relayStartTime = 0;
bool relayPermanent = false;
String relayDeviceName = "JK-BMS-Relay";
unsigned long relayInitTime = 0;  // 中继预初始化完成时间（用于3秒后自动开启）

unsigned long lastBmsRawSendTime = 0;  // 上次发送BMS原始帧的时间

// BMS原始帧发送间隔（可配置）
uint32_t sendIntervalWithCurrent = 6000;   // 有电流时的发送间隔(ms)，默认6秒
uint32_t sendIntervalNoCurrent = 60000;    // 无电流时的发送间隔(ms)，默认60秒

bool whitelistEnabled = false;
bool whitelistAutoLearn = false;

bool autoBalanceCharge = false;       // 充电时自动均衡开关
float autoBalanceChargeVolt = 3.4f;   // 充电时自动均衡阈值（平均单体电压）
bool autoBalanceStatic = false;       // 静态时自动均衡开关
float autoBalanceStaticVolt = 3.0f;   // 静态时自动均衡阈值（平均单体电压）
bool lastAutoBalanceState = false;    // 上次自动均衡执行状态（用于避免重复发送命令）
bool forceAutoBalanceCheck = true;    // 强制检查标记（开关变化时触发）

// 前向声明
void onPhoneWrite(const uint8_t* data, uint16_t length);
void onRelayConnect(const std::string& mac);
void onRelayDisconnect(const std::string& mac);
void resetRelayTimer();
void loadWhitelistFromPrefs();
void saveWhitelistToPrefs();
void handleSERIAL1Data(String data);
void loadApConfigFromPrefs();
void saveApConfigToPrefs();
void loadAutoBalanceFromPrefs();
void saveAutoBalanceToPrefs();
void writeRegister(uint8_t address, uint32_t value, uint8_t length);

void startRelay(bool permanent) {
  if (!relayEnabled) {
    relayEnabled = true;
    relayStartTime = millis();
    relayPermanent = permanent;
    bmsRelay.set_write_callback(onPhoneWrite);
    bmsRelay.set_connect_callback(onRelayConnect);
    bmsRelay.set_disconnect_callback(onRelayDisconnect);
    bmsRelay.set_autolearn_changed_callback(onAutoLearnChanged);
    bmsRelay.set_whitelist_enabled(whitelistEnabled);
    bmsRelay.set_auto_learn(whitelistAutoLearn);
    bmsRelay.begin(relayDeviceName.c_str());
    Serial.printf("[Relay] Enabled (%s), mode=%s\n",
                  relayDeviceName.c_str(),
                  permanent ? "permanent" : "2-min timeout");
    if (whitelistEnabled) {
      Serial.printf("[Relay] Whitelist: ON, auto-learn=%s, count=%d\n",
                    whitelistAutoLearn ? "ON" : "OFF",
                    (int)bmsRelay.get_whitelist().size());
    }
    prefs.begin("jkbms", false);
    prefs.putBool("relay_permanent", permanent);
    prefs.end();
    Serial.printf("[Relay] Permanent mode saved to NVS: %s\n", permanent ? "ON" : "OFF");
  } else {
    if (relayPermanent != permanent) {
      relayPermanent = permanent;
      prefs.begin("jkbms", false);
      prefs.putBool("relay_permanent", permanent);
      prefs.end();
      Serial.printf("[Relay] Permanent mode changed and saved: %s\n", permanent ? "ON" : "OFF");
    }
    relayStartTime = millis();
  }
}

void stopRelay() {
  if (bmsRelay.is_running()) {
    bmsRelay.stop();
    relayEnabled = false;
    relayStartTime = 0;
    if (relayPermanent) {
      relayPermanent = false;
      prefs.begin("jkbms", false);
      prefs.putBool("relay_permanent", false);
      prefs.end();
      Serial.println("[Relay] Permanent mode cleared (stopped)");
    }
  }
}

void resetRelayTimer() {
  if (relayEnabled) {
    relayStartTime = millis();
  }
}

void onRelayConnect(const std::string& mac) {
  resetRelayTimer();
  // 如果自动学习模式开启，白名单可能更新了，保存一下
  if (whitelistAutoLearn && whitelistEnabled) {
    // 同步自动学习状态（可能已被自动关闭）
    whitelistAutoLearn = bmsRelay.is_auto_learn();
    saveWhitelistToPrefs();
  }
}

void onRelayDisconnect(const std::string& mac) {
  resetRelayTimer();
}

// ★ 自动学习状态变化回调 - 当自动学习模式自动关闭时同步到全局变量并保存NVS
void onAutoLearnChanged(bool enabled) {
  whitelistAutoLearn = enabled;
  saveWhitelistToPrefs();
  Serial.printf("[Relay] Auto-learn auto-closed, saved to NVS (auto_learn=%s)\n", enabled ? "ON" : "OFF");
}

void onPhoneWrite(const uint8_t* data, uint16_t length) {
  if (pChr && connected) {
    Serial.printf("[Relay] Forward %d bytes from phone to BMS\n", length);
    pChr->writeValue(data, length, false);
  } else {
    Serial.println("[Relay] Cannot forward: BMS not connected");
  }
}

void loadWhitelistFromPrefs() {
  prefs.begin("relay", true);
  whitelistEnabled = prefs.getBool("wl_en", false);
  whitelistAutoLearn = prefs.getBool("wl_auto", false);
  String wlStr = prefs.getString("wl_list", "");
  prefs.end();

  bmsRelay.clear_whitelist();
  if (wlStr.length() > 0) {
    int start = 0;
    while (start < (int)wlStr.length()) {
      int comma = wlStr.indexOf(',', start);
      String mac = (comma < 0) ? wlStr.substring(start) : wlStr.substring(start, comma);
      mac.trim();
      if (mac.length() == 17) {
        bmsRelay.add_to_whitelist(mac.c_str());
      }
      if (comma < 0) break;
      start = comma + 1;
    }
  }
  bmsRelay.set_whitelist_enabled(whitelistEnabled);
  bmsRelay.set_auto_learn(whitelistAutoLearn);
}

void saveWhitelistToPrefs() {
  String wlStr = "";
  const auto& list = bmsRelay.get_whitelist();
  for (size_t i = 0; i < list.size(); i++) {
    if (i > 0) wlStr += ",";
    wlStr += list[i].c_str();
  }

  prefs.begin("relay", false);
  prefs.putBool("wl_en", whitelistEnabled);
  prefs.putBool("wl_auto", whitelistAutoLearn);
  prefs.putString("wl_list", wlStr);
  prefs.end();
}

void loadAutoBalanceFromPrefs() {
  prefs.begin("auto_balance", true);
  autoBalanceCharge = prefs.getBool("charge_en", false);
  autoBalanceChargeVolt = prefs.getFloat("charge_volt", 3.4f);
  autoBalanceStatic = prefs.getBool("static_en", false);
  autoBalanceStaticVolt = prefs.getFloat("static_volt", 3.0f);
  prefs.end();
  Serial.printf("[AutoBalance] Loaded: charge=%s(%.2fV), static=%s(%.2fV)\n",
                autoBalanceCharge ? "ON" : "OFF", autoBalanceChargeVolt,
                autoBalanceStatic ? "ON" : "OFF", autoBalanceStaticVolt);
}

void saveAutoBalanceToPrefs() {
  prefs.begin("auto_balance", false);
  prefs.putBool("charge_en", autoBalanceCharge);
  prefs.putFloat("charge_volt", autoBalanceChargeVolt);
  prefs.putBool("static_en", autoBalanceStatic);
  prefs.putFloat("static_volt", autoBalanceStaticVolt);
  prefs.end();
}

// ============================================================
//  BMS原始帧发送间隔配置管理
// ============================================================
void loadSendIntervalFromPrefs() {
  prefs.begin("bms_send", true);
  sendIntervalWithCurrent = prefs.getUInt("int_cur", 6000);
  sendIntervalNoCurrent = prefs.getUInt("int_no", 60000);
  prefs.end();
  Serial.printf("[SendInterval] Loaded: withCurrent=%lums, noCurrent=%lums\n",
                (unsigned long)sendIntervalWithCurrent,
                (unsigned long)sendIntervalNoCurrent);
}

void saveSendIntervalToPrefs() {
  prefs.begin("bms_send", false);
  prefs.putUInt("int_cur", sendIntervalWithCurrent);
  prefs.putUInt("int_no", sendIntervalNoCurrent);
  prefs.end();
  Serial.printf("[SendInterval] Saved: withCurrent=%lums, noCurrent=%lums\n",
                (unsigned long)sendIntervalWithCurrent,
                (unsigned long)sendIntervalNoCurrent);
}

// ============================================================
//  AP 配置管理
// ============================================================
void loadApConfigFromPrefs() {
  prefs.begin("ap_config", true);
  apSSID = prefs.getString("ssid", DEFAULT_SSID);
  apPassword = prefs.getString("password", DEFAULT_PASSWORD);
  apPasswordChanged = prefs.getBool("pw_changed", false);
  prefs.end();
  Serial.printf("[AP Config] Loaded: SSID=%s, pw_changed=%d\n", apSSID.c_str(), apPasswordChanged);
}

void saveApConfigToPrefs() {
  prefs.begin("ap_config", false);
  prefs.putString("ssid", apSSID);
  prefs.putString("password", apPassword);
  prefs.putBool("pw_changed", apPasswordChanged);
  prefs.end();
}

// ============================================================
//  串口2：TX=13, RX=12（接收指令 + 输出 BLE hex）
// ============================================================
static const int SERIAL1_TX_PIN = 13;
static const int SERIAL1_RX_PIN = 12;
static String SERIAL1LineBuf;

String uart2ForwardBuffer = "";
unsigned long lastReceiveTime = 0;

// ← 添加：声明 SERIAL1 为 HardwareSerial 对象
HardwareSerial SERIAL1(1);  // 使用 UART1（第二个串口）

// ============================================================
//  BLE 接收缓冲区
// ============================================================
static uint8_t  rxBuf[300];
static uint16_t rxLen       = 0;
static bool     rxStarted   = false;
static bool     rxComplete  = false;

// ============================================================
//  CRC
// ============================================================
static uint8_t jkCrc(const uint8_t* d, uint16_t len) {
  uint8_t c = 0;
  for (uint16_t i = 0; i < len; i++) c += d[i];
  return c;
}

// ============================================================
//  轻量解析 BMS（供自动均衡等后台功能使用）
//  只解析：电流、平均电压、MOS状态
//  CPU 占用约为完整解析的 1/10
// ============================================================
static void parseBmsLight() {
  if (lastRawFrameLen < 80) return;

  const uint8_t* f = lastRawFrame;
  uint8_t frameType = f[4];

  if (frameType == 0x02 && lastRawFrameLen >= 170) {
    // 24S/32S 检测：基于平均电压有效性
    uint16_t avg24 = (f[59] << 8) | f[58];
    uint16_t avg32 = (f[75] << 8) | f[74];
    float avg24V = avg24 * 0.001f;
    float avg32V = avg32 * 0.001f;
    bool avg24Valid = (avg24V >= 2.0f && avg24V <= 5.0f);
    bool avg32Valid = (avg32V >= 2.0f && avg32V <= 5.0f);

    uint8_t off2 = 0;
    float avgVolt = avg24V;

    if (avg32Valid && !avg24Valid && lastRawFrameLen >= 202) {
      off2 = 32;
      avgVolt = avg32V;
    } else if (avg24Valid && !avg32Valid) {
      off2 = 0;
      avgVolt = avg24V;
    } else if (avg32Valid && avg24Valid) {
      // 都有效时，用帧长度判断：200+ 字节为32S
      if (lastRawFrameLen >= 202) {
        off2 = 32;
        avgVolt = avg32V;
      } else {
        off2 = 0;
        avgVolt = avg24V;
      }
    }

    // 电流：S32 @ 126+off2, *0.001A
    int32_t rawCurr = (int32_t)f[126+off2] | ((int32_t)f[127+off2] << 8) |
                      ((int32_t)f[128+off2] << 16) | ((int32_t)f[129+off2] << 24);
    bmsCurrent = rawCurr * 0.001f;

    // 平均电压
    bmsCellAvg = avgVolt;

    // MOS状态
    bmsChargeOn    = f[166+off2] != 0;
    bmsDischargeOn = f[167+off2] != 0;

    bmsSwitchValid = true;
    bmsDataValid = true;
  } else if (frameType == 0x01 && lastRawFrameLen >= 130) {
    bmsChargeOn    = f[118] != 0;
    bmsDischargeOn = f[122] != 0;
    bmsBalanceOn   = f[126] != 0;
    uint32_t rawCapNom = (uint32_t)f[130] | ((uint32_t)f[131] << 8) |
                         ((uint32_t)f[132] << 16) | ((uint32_t)f[133] << 24);
    float capNom = rawCapNom * 0.001f;
    if (capNom >= 1.0f && capNom <= 1000.0f) {
      bmsCapNominal = capNom;
      bmsCapNominalFrom01 = true;
    }
    bmsSwitchValid = true;
  }
}

// ============================================================
//  完整解析 BMS（供网页显示使用）
//  解析：所有单体电压、最高/最低/压差、温度、SOC、电量、密码等
// ============================================================
static void parseBmsFull() {
  if (lastRawFrameLen < 80) {
    bmsSwitchValid = false;
    return;
  }

  const uint8_t* f = lastRawFrame;
  uint8_t frameType = f[4];

  if (frameType == 0x02 && lastRawFrameLen >= 170) {
    bmsSwitchValid = true;
    bmsDataValid = true;

    // ── 解析电池数据（参考 bms-parser.js / 旧.ino）──
    // 24S/32S 检测：基于位图 + 平均电压有效性
    uint32_t bm24 = (uint32_t)f[57] | ((uint32_t)f[56] << 8) |
                    ((uint32_t)f[55] << 16) | ((uint32_t)f[54] << 24);
    uint32_t bm32 = (uint32_t)f[73] | ((uint32_t)f[72] << 8) |
                    ((uint32_t)f[71] << 16) | ((uint32_t)f[70] << 24);

    uint8_t n24 = 0, n32 = 0;
    for (uint8_t i = 0; i < 32; i++) {
      if (bm24 & (1UL << i)) n24++;
      if (bm32 & (1UL << i)) n32++;
    }

    uint16_t avg24 = (f[59] << 8) | f[58];
    uint16_t avg32 = (f[75] << 8) | f[74];
    float avg24V = avg24 * 0.001f;
    float avg32V = avg32 * 0.001f;
    bool avg24Valid = (avg24V >= 2.0f && avg24V <= 5.0f);
    bool avg32Valid = (avg32V >= 2.0f && avg32V <= 5.0f);

    uint8_t off2 = 0;
    uint8_t totalCells = 24;
    uint32_t cellBitmap = bm24;
    uint8_t cellCount = n24;

    // ★ 严格遵循旧.ino 的24S/32S判断逻辑（用户验证显示正确）
    if (avg32Valid && !avg24Valid && lastRawFrameLen >= 202) {
      off2 = 32;
      totalCells = 32;
      cellBitmap = bm32;
      cellCount = n32;
    } else if (avg24Valid && !avg32Valid) {
      off2 = 0;
      totalCells = 24;
      cellBitmap = bm24;
      cellCount = n24;
    } else if (n32 > 0 && n24 == 0) {
      off2 = 32;
      totalCells = 32;
      cellBitmap = bm32;
      cellCount = n32;
    } else if (n24 > 0 && n32 == 0) {
      off2 = 0;
      totalCells = 24;
      cellBitmap = bm24;
      cellCount = n24;
    } else {
      // fallback: 比较电压有效数与位图数量的接近程度
      uint8_t voltCells24 = 0, voltCells32 = 0;
      for (uint8_t i = 0; i < 24; i++) {
        uint16_t rawV = (f[7 + i * 2] << 8) | f[6 + i * 2];
        float v = rawV * 0.001f;
        if (v >= 2.0f && v <= 5.0f) voltCells24++;
      }
      for (uint8_t i = 0; i < 32; i++) {
        uint16_t rawV = (f[7 + i * 2] << 8) | f[6 + i * 2];
        float v = rawV * 0.001f;
        if (v >= 2.0f && v <= 5.0f) voltCells32++;
      }
      if (abs((int)n32 - (int)voltCells32) <= abs((int)n24 - (int)voltCells24)) {
        off2 = 32;
        totalCells = 32;
        cellBitmap = bm32;
        cellCount = n32;
      } else {
        off2 = 0;
        totalCells = 24;
        cellBitmap = bm24;
        cellCount = n24;
      }
    }

    bmsCellCount = cellCount;

    // 电流：S32 @ 126+off2, *0.001A
    int32_t rawCurr = (int32_t)f[126+off2] | ((int32_t)f[127+off2] << 8) |
                      ((int32_t)f[128+off2] << 16) | ((int32_t)f[129+off2] << 24);
    bmsCurrent = rawCurr * 0.001f;

    // MOS状态 @ 166+off2 / 167+off2
    bmsChargeOn    = f[166+off2] != 0;
    bmsDischargeOn = f[167+off2] != 0;

    // 保存每个单体电压（按 totalCells 保存，供 Web 显示）
    for (uint8_t i = 0; i < totalCells; i++) {
      uint16_t rawV = (f[7 + i * 2] << 8) | f[6 + i * 2];
      bmsCellVoltages[i] = rawV * 0.001f;
    }

    // 从已保存的单体电压中计算最高/最低/平均/压差，保证主页与弹窗显示一致
    float vMax = 0.0f, vMin = 10.0f, vSum = 0.0f;
    uint8_t validCnt = 0;
    for (uint8_t i = 0; i < bmsCellCount && i < 32; i++) {
      float v = bmsCellVoltages[i];
      if (v >= 2.0f && v <= 5.0f) {
        if (v > vMax) vMax = v;
        if (v < vMin) vMin = v;
        vSum += v;
        validCnt++;
      }
    }
    if (validCnt > 0) {
      bmsCellMax   = vMax;
      bmsCellMin   = vMin;
      bmsCellAvg   = vSum / validCnt;
      bmsCellDelta = vMax - vMin;
    }

    Serial.printf("[BMS] 0x02 parse: bm24=0x%08X(%d), bm32=0x%08X(%d), avg24=%.3f, avg32=%.3f, totalCells=%d, cellCount=%d, Vmax=%.3f, Vmin=%.3f, delta=%.3f\n",
                  bm24, n24, bm32, n32, avg24V, avg32V, totalCells, bmsCellCount, bmsCellMax, bmsCellMin, bmsCellDelta);

    // 总电压：u32 @ 118+off2, *0.001
    uint32_t rawTV = (uint32_t)f[118+off2] | ((uint32_t)f[119+off2] << 8) |
                     ((uint32_t)f[120+off2] << 16) | ((uint32_t)f[121+off2] << 24);
    bmsTotalVoltage = rawTV * 0.001f;

    // 温度：s16 @ 130+off2 / 132+off2, *0.1
    int16_t rawT1 = (int16_t)((f[131+off2] << 8) | f[130+off2]);
    int16_t rawT2 = (int16_t)((f[133+off2] << 8) | f[132+off2]);
    bmsTemp1 = rawT1 * 0.1f;
    bmsTemp2 = rawT2 * 0.1f;

    // SOC：u8 @ 141+off2
    bmsSoc = f[141+off2];

    // MOS管温度：32S版本@112+off2, 24S版本@134+off2, s16, *0.1
    uint8_t mosTempOff = (off2 == 32) ? (112 + off2) : (134 + off2);
    int16_t rawMosTemp = (int16_t)((f[mosTempOff+1] << 8) | f[mosTempOff]);
    bmsMosTemp = rawMosTemp * 0.1f;

    // 标称总电量：u32 @ 146+off2, *0.001 (Ah)
    // 优先使用0x01帧的值，0x01未提供时才用0x02帧
    if (!bmsCapNominalFrom01) {
      uint32_t rawCapNom = (uint32_t)f[146+off2] | ((uint32_t)f[147+off2] << 8) |
                           ((uint32_t)f[148+off2] << 16) | ((uint32_t)f[149+off2] << 24);
      bmsCapNominal = rawCapNom * 0.001f;
    }

    static unsigned long lastPrint = 0;
    if (millis() - lastPrint > 10000) {
      Serial.printf("[BMS] 0x02: charge=%d, discharge=%d, current=%.2fA, Vmax=%.3f, Vmin=%.3f, Vtot=%.2f, SOC=%d%%, T1=%.1f\n",
                    bmsChargeOn, bmsDischargeOn, bmsCurrent,
                    bmsCellMax, bmsCellMin, bmsTotalVoltage, bmsSoc, bmsTemp1);
      lastPrint = millis();
    }
  } else if (frameType == 0x01 && lastRawFrameLen >= 130) {
    // 0x01 settings 帧 —— 开关设置（权威值，覆盖0x02的MOS状态） + 额定容量
    bmsChargeOn    = f[118] != 0;  // 充电开关
    bmsDischargeOn = f[122] != 0;  // 放电开关
    bmsBalanceOn   = f[126] != 0;  // 均衡开关
    uint32_t rawCapNom = (uint32_t)f[130] | ((uint32_t)f[131] << 8) |
                         ((uint32_t)f[132] << 16) | ((uint32_t)f[133] << 24);
    float capNom = rawCapNom * 0.001f;
    if (capNom >= 1.0f && capNom <= 1000.0f) {
      bmsCapNominal = capNom;
      bmsCapNominalFrom01 = true;
    }
    bmsSwitchValid = true;
    Serial.printf("[BMS] 0x01 settings frame: charge=%d, discharge=%d, balance=%d, capNom=%.2fAh\n",
                  bmsChargeOn, bmsDischargeOn, bmsBalanceOn, bmsCapNominal);
  } else if (frameType == 0x03 && lastRawFrameLen >= 140) {
    // 0x03 device info 帧 —— 设备信息（参考 jk_bms_ble.cpp）
    // 设备密码：偏移 62，16字节字符串
    char devPwd[17];
    uint8_t devLen = 0;
    for (uint8_t i = 0; i < 16; i++) {
      if (f[62 + i] == 0) break;
      devPwd[devLen++] = (char)f[62 + i];
    }
    devPwd[devLen] = '\0';
    bmsDevicePwd = String(devPwd);

    // 设置密码：偏移 118，16字节字符串
    char setupPwd[17];
    uint8_t setupLen = 0;
    for (uint8_t i = 0; i < 16; i++) {
      if (f[118 + i] == 0) break;
      setupPwd[setupLen++] = (char)f[118 + i];
    }
    setupPwd[setupLen] = '\0';
    bmsSetupPwd = String(setupPwd);

    Serial.printf("[BMS] 0x03 device info: device_pwd=%s, setup_pwd=%s\n",
                  bmsDevicePwd.c_str(), bmsSetupPwd.c_str());
  } else {
    bmsSwitchValid = false;
  }
}

// ============================================================
//  向 BMS 写寄存器
// ============================================================
void writeRegister(uint8_t address, uint32_t value, uint8_t length) {
  if (!pChr) return;
  uint8_t frame[20] = {0xAA, 0x55, 0x90, 0xEB, address, length};
  frame[6]  = value;
  frame[7]  = value >> 8;
  frame[8]  = value >> 16;
  frame[9]  = value >> 24;
  frame[19] = jkCrc(frame, 19);
  pChr->writeValue((const uint8_t*)frame, (size_t)sizeof(frame), false);
}

void requestDeviceInfo() {
  if (!pChr || !connected) return;
  uint8_t req[20] = {0xAA, 0x55, 0x90, 0xEB, 0x03, 0x00};
  req[19] = jkCrc(req, 19);
  pChr->writeValue((const uint8_t*)req, (size_t)sizeof(req), false);
  Serial.println("[BMS] Requested device info (0x03)");
}

// ============================================================
//  将原始帧通过串口1输出（hex 字符串，网页端解析）
//  优化：连续2个以上的0用!n!标记，开头改为b:r,
// ============================================================
static void sendRawFrameToSERIAL1() {
  if (!connected) {
    SERIAL1.println("b:error,not connected");
    return;
  }
  if (lastRawFrameLen == 0) {
    SERIAL1.println("b:error,no data");
    return;
  }

  SERIAL1.print("b:r,");
  uint16_t zeroCount = 0;
  for (uint16_t i = 0; i < lastRawFrameLen; i++) {
    if (lastRawFrame[i] == 0) {
      zeroCount++;
    } else {
      if (zeroCount >= 2) {
        SERIAL1.print('!');
        SERIAL1.print(zeroCount);
        SERIAL1.print('!');
      } else if (zeroCount == 1) {
        SERIAL1.print("00");
      }
      zeroCount = 0;
      if (lastRawFrame[i] < 0x10) SERIAL1.print('0');
      SERIAL1.print(lastRawFrame[i], HEX);
    }
  }
  if (zeroCount >= 2) {
    SERIAL1.print('!');
    SERIAL1.print(zeroCount);
    SERIAL1.print('!');
  } else if (zeroCount == 1) {
    SERIAL1.print("00");
  }
  SERIAL1.print("\r\n");
  Serial.println("SERIAL1 raw frame sent");
}

// ============================================================
//  BLE 通知回调
// ============================================================
void notifyCB(NimBLERemoteCharacteristic* c, uint8_t* pData, size_t length, bool isNotify) {
  lastNotifyTime = millis();

  // 实时中继给手机App（模拟真实BMS的通知行为）
  bmsRelay.notify_bms_data(pData, length);

  if (pData[0]==0x55 && pData[1]==0xAA && pData[2]==0xEB && pData[3]==0x90) {
    rxLen = 0; rxStarted = true; rxComplete = false;
    for (size_t i = 0; i < length; i++) rxBuf[rxLen++] = pData[i];
  } else if (rxStarted && !rxComplete) {
    for (size_t i = 0; i < length; i++) {
      rxBuf[rxLen++] = pData[i];
      if (rxLen >= 300) {
        rxComplete = true; rxStarted = false;
        memcpy(lastRawFrame, rxBuf, rxLen);
        lastRawFrameLen = rxLen;
        Serial.printf("Raw frame saved, type=0x%02X, len=%d\n", rxBuf[4], rxLen);
        // 始终做轻量解析（供自动均衡等后台功能用）
        parseBmsLight();
        // 手机连接热点时才做完整解析（供网页显示用）
        if (bmsParsingEnabled) {
          parseBmsFull();
        }
        break;
      }
    }
  }
}

// ============================================================
//  BLE 回调类
// ============================================================
class ClientCB : public NimBLEClientCallbacks {
  void onConnect(NimBLEClient* c) override {
    connected = true; connState = STATE_CONNECTED;
    bleConnectedSince = millis();  // ★ 记录连接时间，用于WiFi自动关闭
    Serial.println("BLE connected");
  }
  void onDisconnect(NimBLEClient* c, int reason) override {
    connected = false;
    doConnect = false;
    connState = wantConnection ? STATE_DISCONNECTED : STATE_IDLE;
    // ★ 断线时重新开启WiFi（如果之前自动关闭了）
    if (wifiOff) {
      WiFi.mode(WIFI_AP);
      WiFi.softAP(apSSID.c_str(), apPassword.c_str());
      WiFi.setTxPower(WIFI_POWER_8_5dBm);
      // ★ 重新应用beacon间隔（否则回到默认100ms）
      esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
      wifi_config_t cfg;
      esp_wifi_get_config(WIFI_IF_AP, &cfg);
      cfg.ap.beacon_interval = 1000;
      esp_wifi_set_config(WIFI_IF_AP, &cfg);
      wifiOff = false;
      Serial.println("WiFi re-enabled (BLE disconnected)");
    }
    // 重置开关状态
    bmsSwitchValid = false;
    bmsChargeOn = false;
    bmsDischargeOn = false;
    bmsBalanceOn = false;
    bmsDataValid = false;
    bmsCurrent = 0.0f;
    bmsCellMax = bmsCellMin = bmsCellAvg = bmsCellDelta = 0.0f;
    bmsTotalVoltage = 0.0f;
    bmsSoc = 0;
    bmsTemp1 = bmsTemp2 = 0.0f;
    bmsMosTemp = 0.0f;
    bmsCapNominal = 0.0f;
    bmsCapNominalFrom01 = false;
    bmsDevicePwd = "";
    bmsSetupPwd = "";
    Serial.printf("BLE disconnected, reason=%d\n", reason);
  }
};

class ScanCB : public NimBLEScanCallbacks {
  void onResult(const NimBLEAdvertisedDevice* dev) override {
    if (dev->getAddress().toString() == targetMAC && !connected && !doConnect) {
      Serial.printf("Found: %s\n", targetMAC.c_str());
      advDevice = dev; doConnect = true; connState = STATE_CONNECTING;
      NimBLEDevice::getScan()->stop();
    }
  }
} scanCB;

// ============================================================
//  连接到 BMS
// ============================================================
bool connectToServer() {
  NimBLEClient* pClient = NimBLEDevice::getClientByPeerAddress(advDevice->getAddress());
  if (!pClient) {
    pClient = NimBLEDevice::createClient();
    pClient->setClientCallbacks(new ClientCB(), true);
    pClient->setConnectionParams(60, 60, 1, 400);  // 连接间隔7.5ms，Slave Latency=1，超时5000ms
    pClient->setConnectTimeout(8000);  // 延长连接超时时间
  }
  if (!pClient->connect(advDevice)) { connState = STATE_DISCONNECTED; return false; }

  NimBLERemoteService* pSvc = pClient->getService("ffe0");
  if (pSvc) {
    pChr = pSvc->getCharacteristic("ffe1");
    if (pChr && pChr->canNotify() && pChr->subscribe(true, notifyCB)) {
      delay(500);
      writeRegister(0x97, 0, 0);   // 请求设备信息（某些固件返回0x01设置帧，某些返回0x03）
      delay(500);
      writeRegister(0x96, 0, 0);   // 请求电池数据（0x02响应：电压+电流+SOC）
      return true;
    }
  }
  connState = STATE_DISCONNECTED;
  return false;
}



// ============================================================
//  setup / loop
// ============================================================
void setup() {
  Serial.begin(115200);
  SERIAL1.begin(115200, SERIAL_8N1, SERIAL1_RX_PIN, SERIAL1_TX_PIN);

  // 加载AP配置
  loadApConfigFromPrefs();

  // 加载BMS原始帧发送间隔配置
  loadSendIntervalFromPrefs();

  prefs.begin("jkbms", true);
  String savedMac = prefs.getString("mac", "");
  String savedRelayName = prefs.getString("relay_name", "JK-BMS-Relay");
  bool savedRelayPermanent = prefs.getBool("relay_permanent", false);
  prefs.end();

  if (savedMac.length() == 17) {
    targetMAC = savedMac.c_str();
    connState = STATE_SCANNING;
    wantConnection = true;
    lastScanTime = 0;
    Serial.printf("Saved MAC: %s (auto-connecting...)\n", targetMAC.c_str());
  }

  if (savedRelayName.length() > 0 && savedRelayName.length() <= 20) {
    relayDeviceName = savedRelayName;
    Serial.printf("Saved relay name: %s\n", relayDeviceName.c_str());
  }

  relayPermanent = savedRelayPermanent;
  if (relayPermanent) {
    Serial.println("[Relay] Permanent mode: ON (saved in NVS)");
  }

  // ← 改为 AP 模式（低功耗：设完MAC后WiFi基本闲置）
  WiFi.mode(WIFI_AP);
  WiFi.softAP(apSSID.c_str(), apPassword.c_str());
  WiFi.setTxPower(WIFI_POWER_8_5dBm);  // ★ 降低WiFi发射功率

  // ★ WiFi省电：增大beacon间隔 + 允许modem休眠
  esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
  wifi_config_t wifi_cfg;
  esp_wifi_get_config(WIFI_IF_AP, &wifi_cfg);
  wifi_cfg.ap.beacon_interval = 1000;  // beacon从100ms→1000ms，射频空闲时间x10
  esp_wifi_set_config(WIFI_IF_AP, &wifi_cfg);

  IPAddress apIP = WiFi.softAPIP();
  Serial.printf("AP Mode: %s\n", apSSID.c_str());
  Serial.printf("IP: %s\n", apIP.toString().c_str());
  if (!apPasswordChanged) {
    Serial.println("[AP] WARNING: Using default password! Please change it.");
  }

  setupWebServer();

  loadWhitelistFromPrefs();
  Serial.printf("[Whitelist] Loaded: enabled=%d, auto_learn=%d, count=%d\n",
                whitelistEnabled, whitelistAutoLearn, (int)bmsRelay.get_whitelist().size());

  loadAutoBalanceFromPrefs();

  NimBLEDevice::init("JKBMS-Client");
  NimBLEDevice::setPower(3);               // ★ 1=+3dBm，2=+6dBm 3=+9dBm，BLE信号强度
  pScan = NimBLEDevice::getScan();
  pScan->setScanCallbacks(&scanCB);
  pScan->setInterval(500);                 // ★ 扫描间隔500（原100）→ 占空比20%
  pScan->setWindow(100);                   // ★ 窗口100，每次扫100ms
  pScan->setActiveScan(true);

  // ★ 预初始化中继GATT服务（开机一次性完成，首次开启中继零延迟）
  bmsRelay.init();
  relayInitTime = millis();  // 记录初始化时间，loop中2秒后自动开启

  // ★ 开机2秒后自动开启中继（2分钟模式），无需手动发relayon
  Serial.println("[Relay] Will auto-start 2s after init (2-min timeout)");

  Serial.println("Ready.");
}

void loop() {
  server.handleClient();

  // ========================================================
  // 串口2数据接收处理
  // ========================================================
  while (SERIAL1.available()) {
    char c = (char)SERIAL1.read();
    if (c == '\r' || c == '\n') continue;
    uart2ForwardBuffer += c;
    lastReceiveTime = millis();
  }

  // 超过10ms没有新字符，认为一帧结束
  if (uart2ForwardBuffer.length() > 0 && millis() - lastReceiveTime > 10) {
    uart2ForwardBuffer.trim();
    Serial.print("[SERIAL1 收到] ");
    Serial.println(uart2ForwardBuffer);
    handleSERIAL1Data(uart2ForwardBuffer);
    uart2ForwardBuffer = "";
  }

  // ========================================================
  // 手动断开后2分钟自动重连
  // ========================================================
  if (isManualDisconnect && !connected && !wantConnection) {
    unsigned long elapsed = millis() - disconnectTime;
    if (elapsed >= 120000) {  // 120000ms = 2分钟
      Serial.println("2min passed, auto-reconnecting...");
      isManualDisconnect = false;
      wantConnection = true;
      connState = STATE_SCANNING;
      lastScanTime = 0;
    }
  }

  // ========================================================
  // BLE连接管理
  // ========================================================
  if (doConnect && !connected) {
    connectToServer();
    doConnect = false;
  }

  if (connected && millis() - lastNotifyTime > 10000) {
    Serial.println("Notify timeout, reconnecting...");
    if (advDevice) {
      NimBLEClient* c = NimBLEDevice::getClientByPeerAddress(advDevice->getAddress());
      if (c) c->disconnect();
    }
  }

  if (wantConnection && !connected && !targetMAC.empty() && !doConnect) {
    if (millis() - lastScanTime >= 10000) {
      connState = STATE_SCANNING;
      pScan->start(5000, false, true);
      lastScanTime = millis();
    }
  }

  // ========================================================
  // ★ 定时读取 BLE RSSI 信号强度
  // ========================================================
  static unsigned long lastRssiRead = 0;
  if (millis() - lastRssiRead >= 5000) {
    lastRssiRead = millis();
    // BLE Client：读取与BMS的连接信号
    if (connected && advDevice) {
      NimBLEClient* c = NimBLEDevice::getClientByPeerAddress(advDevice->getAddress());
      if (c && c->isConnected()) {
        bmsRssi = c->getRssi();
      }
    } else {
      bmsRssi = 0;
    }
    // BLE Server（中继）：通过NimBLE底层API读取手机的连接信号
    if (relayEnabled && bmsRelay.is_phone_connected()) {
      uint16_t handle = bmsRelay.get_conn_handle();
      if (handle != 0xFFFF) {
        int8_t rssi = 0;
        if (ble_gap_conn_rssi(handle, &rssi) == 0) {
          relayRssi = rssi;
        }
      }
    } else {
      relayRssi = 0;
    }
  }

  // ========================================================
  // ★ WiFi自动关闭：BLE稳定连接10分钟后关闭WiFi
  //    （MAC设置基本是一次性的，WiFi闲置白费电）
  //    BLE断线时会自动重新开启WiFi
  // ========================================================
  if (!wifiOff && connected && bleConnectedSince > 0) {
    if (millis() - bleConnectedSince >= 600000) {  // 10分钟
      WiFi.mode(WIFI_OFF);
      wifiOff = true;
      Serial.println("WiFi auto-off (saved ~30mA) → ESP32降温");
    }
  }

  // ========================================================
  // ★ 开机3秒后自动开启中继
  //    永久模式：以永久模式启动
  //    非永久模式：57秒超时模式
  // ========================================================
  if (relayInitTime > 0 && !relayEnabled && millis() - relayInitTime >= 3000) {
    startRelay(relayPermanent);
    if (relayPermanent) {
      Serial.println("[Relay] Auto-started 3s after init (permanent mode, from NVS)");
    } else {
      Serial.println("[Relay] Auto-started 3s after init (57s timeout)");
    }
    relayInitTime = 0;  // 只触发一次
  }

  // ========================================================
  // ★ 中继服务器57秒超时自动关闭
  //    （手机连接时重置计时器，断开后继续倒计时）
  // ========================================================
  if (relayEnabled && !bmsRelay.is_phone_connected() && !relayPermanent) {
    if (millis() - relayStartTime >= RELAY_TIMEOUT) {
      Serial.println("57s timeout, stopping relay...");
      stopRelay();
    }
  }

  // ========================================================
  // ★ 自动均衡执行逻辑（不依赖BMS连接状态）
  //    充电时：充电状态 + 平均电压>=阈值 → 开均衡
  //    静态时：静态状态 + 平均电压>=阈值 → 开均衡
  //    不满足条件 → 关均衡
  // ========================================================
  static unsigned long lastAutoBalanceCheck = 0;
  if (millis() - lastAutoBalanceCheck >= 3000) {  // 每3秒检查一次
    lastAutoBalanceCheck = millis();

    bool shouldBalanceOn = false;
    bool isCharging = bmsDataValid && bmsCurrent > 0.5f;      // 充电状态：电流>0.5A
    bool isStatic = bmsDataValid && fabs(bmsCurrent) < 0.1f; // 静态状态：电流<0.1A
    bool isDischarging = bmsDataValid && bmsCurrent < -0.5f;  // 放电状态：电流<-0.5A
    float avgVolt = bmsCellAvg;

    // 充电时自动均衡：充电状态 + 平均电压>=阈值
    if (autoBalanceCharge && isCharging && avgVolt >= autoBalanceChargeVolt) {
      shouldBalanceOn = true;
      Serial.printf("[AutoBalance] Charge mode: current=%.2fA, avg=%.3fV >= %.2fV → ON\n",
                    bmsCurrent, avgVolt, autoBalanceChargeVolt);
    }

    // 静态时自动均衡：静态状态 + 平均电压>=阈值（静态和放电互斥）
    if (autoBalanceStatic && isStatic && avgVolt >= autoBalanceStaticVolt) {
      shouldBalanceOn = true;
      Serial.printf("[AutoBalance] Static mode: current=%.2fA, avg=%.3fV >= %.2fV → ON\n",
                    bmsCurrent, avgVolt, autoBalanceStaticVolt);
    }

    // 不满足条件时关闭均衡（只要任一开关开启且条件不满足就关闭）
    if ((autoBalanceCharge || autoBalanceStatic) && !shouldBalanceOn) {
      Serial.printf("[AutoBalance] Conditions not met: current=%.2fA, avg=%.3fV → OFF\n",
                    bmsCurrent, avgVolt);
    }

    // 只有当至少一个自动开关开启时，才执行自动控制
    // 两个自动开关都关闭时，不干预均衡状态（完全由手动控制）
    if (autoBalanceCharge || autoBalanceStatic) {
      // 与 bmsBalanceOn（BMS实际状态）比较，避免状态脱节
      if (forceAutoBalanceCheck || shouldBalanceOn != bmsBalanceOn) {
        forceAutoBalanceCheck = false;
        lastAutoBalanceState = shouldBalanceOn;
        writeRegister(0x1F, shouldBalanceOn ? 1 : 0, 4);
        bmsBalanceOn = shouldBalanceOn;  // 立即更新，网页状态实时同步
        delay(200);
        writeRegister(0x97, 0, 0);  // 主动请求0x01帧，确认均衡状态生效
        Serial.printf("[AutoBalance] Sent balance command: %s (was %s)\n",
                      shouldBalanceOn ? "ON" : "OFF", bmsBalanceOn ? "ON" : "OFF");
      }
    } else {
      forceAutoBalanceCheck = false;
    }
  }

  // ========================================================
  // ★ BMS原始帧定时发送（给4G模块转发）
  //    有充放电电流时用 sendIntervalWithCurrent，无电流时用 sendIntervalNoCurrent
  //    可通过 UART 命令 sendfreq,current,ms / sendfreq,static,ms 调整
  // ========================================================
  if (connected && bmsDataValid) {
    unsigned long interval = fabs(bmsCurrent) > 0.01f ? sendIntervalWithCurrent : sendIntervalNoCurrent;
    if (millis() - lastBmsRawSendTime >= interval) {
      sendRawFrameToSERIAL1();
      lastBmsRawSendTime = millis();
      Serial.printf("[BMS] Raw frame sent (interval=%lus, current=%.2fA)\n",
                    interval / 1000, bmsCurrent);
    }
  }

  // ========================================================
  // 根据是否有手机连接热点控制原始帧解析
  // ========================================================
  bool enableParsing = (WiFi.softAPgetStationNum() > 0);
  if (enableParsing != bmsParsingEnabled) {
    bmsParsingEnabled = enableParsing;
    Serial.printf("Frame parsing %s (AP stations: %d)\n",
                  bmsParsingEnabled ? "enabled" : "disabled",
                  WiFi.softAPgetStationNum());
  }

  delay(100);  // ★ 从10ms改为100ms → CPU空闲率从~0%提升到~90%
}

// ============================================================
// 处理串口2数据
// ============================================================
void handleSERIAL1Data(String data) {
  // 清理不可见字符
  String clean = "";
  for (int i = 0; i < data.length(); i++) {
    char c = data[i];
    if (c >= 32 && c < 127) clean += c;
  }
  clean.trim();

  Serial.print("[handleSERIAL1Data] '");
  Serial.print(clean);
  Serial.println("'");

  // ── BMS原始帧发送频率设置 ──────────────────────
  // 格式: sendfreq,current,5000  （有电流时每5000ms发一次，≥500ms）
  // 格式: sendfreq,static,30000  （无电流时每30000ms发一次，≥1000ms）
  // 格式: sendfreq,get           （查询当前设置）
  if (clean.startsWith("sendfreq,")) {
    String sub = clean.substring(9);
    sub.trim();
    if (sub.equalsIgnoreCase("get")) {
      char buf[128];
      snprintf(buf, sizeof(buf), "sendfreq:current=%lu,static=%lu",
               (unsigned long)sendIntervalWithCurrent,
               (unsigned long)sendIntervalNoCurrent);
      SERIAL1.println(buf);
      Serial.printf("[TX21→网页] %s\n", buf);
    } else {
      int comma = sub.indexOf(',');
      if (comma > 0) {
        String mode = sub.substring(0, comma);
        String valStr = sub.substring(comma + 1);
        mode.trim(); valStr.trim();
        uint32_t val = valStr.toInt();
        if (mode.equalsIgnoreCase("current")) {
          if (val >= 500) {
            sendIntervalWithCurrent = val;
            saveSendIntervalToPrefs();
            SERIAL1.printf("sendfreq:current,ok,%lu\n", (unsigned long)val);
            Serial.printf("[SendFreq] current interval set to %lums\n", (unsigned long)val);
          } else {
            SERIAL1.println("sendfreq:current,error,min 500ms");
          }
        } else if (mode.equalsIgnoreCase("static")) {
          if (val >= 1000) {
            sendIntervalNoCurrent = val;
            saveSendIntervalToPrefs();
            SERIAL1.printf("sendfreq:static,ok,%lu\n", (unsigned long)val);
            Serial.printf("[SendFreq] static interval set to %lums\n", (unsigned long)val);
          } else {
            SERIAL1.println("sendfreq:static,error,min 1000ms");
          }
        } else {
          SERIAL1.println("sendfreq:error,unknown mode");
        }
      } else {
        SERIAL1.println("sendfreq:error,invalid format");
      }
    }
  }

  // ── 查询蓝牙状态 ──────────────────────────
  else if (clean.equalsIgnoreCase("getblestatus")) {
    Serial.println("[ESP32] 查询蓝牙状态...");
    char buf[128];
    snprintf(buf, sizeof(buf), "blestatus:%s,%s,%s",
             stateStr(),
             targetMAC.c_str(),
             connected ? "1" : "0");
    SERIAL1.println(buf);
    Serial.print("[TX21→网页] ");
    Serial.println(buf);
  }

  // ── 开启中继服务器 ──────────────────────────
  else if (clean.equalsIgnoreCase("relayon")) {
    Serial.println("SERIAL1 command: relayon");
    if (!relayEnabled) {
      startRelay(false);
    } else {
      Serial.println("[Relay] Already enabled");
    }
    resetRelayTimer();
    SERIAL1.println("relay:on");
    Serial.println("[TX21] relay:on");
  }
  else if (clean.equalsIgnoreCase("relayonpermanent")) {
    Serial.println("SERIAL1 command: relayonpermanent");
    startRelay(true);
    Serial.println("[Relay] Permanent mode enabled");
    SERIAL1.println("relay:on");
    Serial.println("[TX21] relay:on");
  }

  // ── 关闭中继服务器 ──────────────────────────
  else if (clean.equalsIgnoreCase("relayoff")) {
    Serial.println("SERIAL1 command: relayoff");
    stopRelay();
    SERIAL1.println("relay:off");
    Serial.println("[TX21] relay:off");
  }

  // ── 查询中继状态 ──────────────────────────
  else if (clean.equalsIgnoreCase("getrelaystatus")) {
    Serial.println("[ESP32] 查询中继状态...");
    char buf[128];
    unsigned long remaining = 0;
    bool isRunning = bmsRelay.is_running();
    if (isRunning && !bmsRelay.is_phone_connected() && !relayPermanent) {
      remaining = (RELAY_TIMEOUT - (millis() - relayStartTime)) / 1000;
      if (remaining > RELAY_TIMEOUT / 1000) remaining = 0;
    }
    snprintf(buf, sizeof(buf), "relaystatus:%s,%s,%lu,%s",
             isRunning ? "on" : "off",
             bmsRelay.is_phone_connected() ? "1" : "0",
             remaining,
             relayPermanent ? "permanent" : "timeout");
    SERIAL1.println(buf);
    Serial.print("[TX21→网页] ");
    Serial.println(buf);
  }

  // ── BMS 开关控制（充电/放电/均衡）──────────────────
  // 寄存器（参考 jk_bms_ble/switch/__init__.py JK02_24S）:
  //   充电=0x1D, 放电=0x1E, 均衡=0x1F
  else if (clean.equalsIgnoreCase("chargeon")) {
    Serial.println("SERIAL1 command: chargeon");
    if (connected) { writeRegister(0x1D, 1, 4); SERIAL1.println("switch:charge:on"); }
    else { SERIAL1.println("switch:charge:error,not connected"); }
  }
  else if (clean.equalsIgnoreCase("chargeoff")) {
    Serial.println("SERIAL1 command: chargeoff");
    if (connected) { writeRegister(0x1D, 0, 4); SERIAL1.println("switch:charge:off"); }
    else { SERIAL1.println("switch:charge:error,not connected"); }
  }
  else if (clean.equalsIgnoreCase("dischargeon")) {
    Serial.println("SERIAL1 command: dischargeon");
    if (connected) { writeRegister(0x1E, 1, 4); SERIAL1.println("switch:discharge:on"); }
    else { SERIAL1.println("switch:discharge:error,not connected"); }
  }
  else if (clean.equalsIgnoreCase("dischargeoff")) {
    Serial.println("SERIAL1 command: dischargeoff");
    if (connected) { writeRegister(0x1E, 0, 4); SERIAL1.println("switch:discharge:off"); }
    else { SERIAL1.println("switch:discharge:error,not connected"); }
  }
  else if (clean.equalsIgnoreCase("balanceon")) {
    Serial.println("SERIAL1 command: balanceon");
    if (connected) { writeRegister(0x1F, 1, 4); SERIAL1.println("switch:balance:on"); }
    else { SERIAL1.println("switch:balance:error,not connected"); }
  }
  else if (clean.equalsIgnoreCase("balanceoff")) {
    Serial.println("SERIAL1 command: balanceoff");
    if (connected) { writeRegister(0x1F, 0, 4); SERIAL1.println("switch:balance:off"); }
    else { SERIAL1.println("switch:balance:error,not connected"); }
  }

  // ── 自动均衡控制 ──────────────────────────
  // 格式: autobal,charge,on|off          开关充电自动均衡
  // 格式: autobal,static,on|off          开关静态自动均衡
  // 格式: autobal,volt,charge,3.40       设置充电均衡阈值
  // 格式: autobal,volt,static,3.00       设置静态均衡阈值
  // 格式: autobal,get                    查询当前状态
  else if (clean.startsWith("autobal,")) {
    String sub = clean.substring(8);
    sub.trim();

    if (sub.equalsIgnoreCase("get")) {
      // 查询当前自动均衡状态
      char buf[128];
      snprintf(buf, sizeof(buf), "autobal:charge=%s,charge_volt=%.2f,static=%s,static_volt=%.2f",
               autoBalanceCharge ? "on" : "off", autoBalanceChargeVolt,
               autoBalanceStatic ? "on" : "off", autoBalanceStaticVolt);
      SERIAL1.println(buf);
      Serial.printf("[AutoBalance] Status: %s\n", buf);
    }
    else if (sub.startsWith("charge,")) {
      String val = sub.substring(7);
      val.trim();
      if (val.equalsIgnoreCase("on")) {
        autoBalanceCharge = true;
        forceAutoBalanceCheck = true;
        saveAutoBalanceToPrefs();
        char buf[64];
        snprintf(buf, sizeof(buf), "autobal:charge,on,%.2f", autoBalanceChargeVolt);
        SERIAL1.println(buf);
        Serial.println("[AutoBalance] Charge mode: ON");
      } else if (val.equalsIgnoreCase("off")) {
        autoBalanceCharge = false;
        forceAutoBalanceCheck = true;
        saveAutoBalanceToPrefs();
        char buf[64];
        snprintf(buf, sizeof(buf), "autobal:charge,off,%.2f", autoBalanceChargeVolt);
        SERIAL1.println(buf);
        Serial.println("[AutoBalance] Charge mode: OFF");
      } else {
        SERIAL1.println("autobal:error,invalid charge value");
      }
    }
    else if (sub.startsWith("static,")) {
      String val = sub.substring(7);
      val.trim();
      if (val.equalsIgnoreCase("on")) {
        autoBalanceStatic = true;
        forceAutoBalanceCheck = true;
        saveAutoBalanceToPrefs();
        char buf[64];
        snprintf(buf, sizeof(buf), "autobal:static,on,%.2f", autoBalanceStaticVolt);
        SERIAL1.println(buf);
        Serial.println("[AutoBalance] Static mode: ON");
      } else if (val.equalsIgnoreCase("off")) {
        autoBalanceStatic = false;
        forceAutoBalanceCheck = true;
        saveAutoBalanceToPrefs();
        char buf[64];
        snprintf(buf, sizeof(buf), "autobal:static,off,%.2f", autoBalanceStaticVolt);
        SERIAL1.println(buf);
        Serial.println("[AutoBalance] Static mode: OFF");
      } else {
        SERIAL1.println("autobal:error,invalid static value");
      }
    }
    else if (sub.startsWith("volt,charge,")) {
      String valStr = sub.substring(12);
      valStr.trim();
      float v = valStr.toFloat();
      if (v >= 2.0f && v <= 5.0f) {
        autoBalanceChargeVolt = v;
        forceAutoBalanceCheck = true;
        saveAutoBalanceToPrefs();
        char buf[64];
        snprintf(buf, sizeof(buf), "autobal:volt,charge,%.2f", autoBalanceChargeVolt);
        SERIAL1.println(buf);
        Serial.printf("[AutoBalance] Charge volt set: %.2fV\n", v);
      } else {
        SERIAL1.println("autobal:error,volt out of range");
      }
    }
    else if (sub.startsWith("volt,static,")) {
      String valStr = sub.substring(12);
      valStr.trim();
      float v = valStr.toFloat();
      if (v >= 2.0f && v <= 5.0f) {
        autoBalanceStaticVolt = v;
        forceAutoBalanceCheck = true;
        saveAutoBalanceToPrefs();
        char buf[64];
        snprintf(buf, sizeof(buf), "autobal:volt,static,%.2f", autoBalanceStaticVolt);
        SERIAL1.println(buf);
        Serial.printf("[AutoBalance] Static volt set: %.2fV\n", v);
      } else {
        SERIAL1.println("autobal:error,volt out of range");
      }
    }
    else {
      SERIAL1.println("autobal:error,invalid format");
    }
  }

  else {
    Serial.print("[未识别] ");
    Serial.println(clean);
  }
}
