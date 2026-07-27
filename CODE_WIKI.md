# JK BMS 4G 监控系统 · Code Wiki

> 一套面向 **JK BMS(锂电池管理系统)** 的远程监控方案:ESP32-S3 通过 BLE 读取 BMS 数据,经 4G 模块上报 MQTT;Node.js 服务端负责协议解析、数据存储、告警、Home Assistant 集成与可视化看板。

---

## 目录

1. [项目概览](#1-项目概览)
2. [整体架构](#2-整体架构)
3. [目录结构](#3-目录结构)
4. [核心模块职责](#4-核心模块职责)
5. [关键类与函数说明](#5-关键类与函数说明)
6. [数据流与通信协议](#6-数据流与通信协议)
7. [数据库设计](#7-数据库设计)
8. [REST API 与 WebSocket](#8-rest-api-与-websocket)
9. [依赖关系](#9-依赖关系)
10. [项目运行方式](#10-项目运行方式)
11. [关键设计要点](#11-关键设计要点)

---

## 1. 项目概览

| 项 | 说明 |
|---|---|
| 项目名称 | JK BMS 4G 监控系统 |
| 业务领域 | 锂电池 BMS 物联网监控 |
| 硬件平台 | ESP32-S3(Arduino 框架)+ JK BMS(BLE)+ 4G 模块 |
| 服务端平台 | Node.js 18(Express + ws + mqtt + sqlite3) |
| 部署方式 | ESP32 烧录固件 + 服务端 Docker Compose |
| 集成生态 | Home Assistant(MQTT Discovery)、手机 JK BMS App |
| 仓库布局 | 单仓库,两子目录:`Node-RED/`(服务端)、`esp32s3-arduino/`(固件) |

---

## 2. 整体架构

```
┌──────────────┐   BLE    ┌──────────────────────────┐  UART1  ┌──────────┐  MQTT  ┌────────────────────────┐  HTTP/WS  ┌──────────────┐
│   JK BMS     │◀────────▶│   ESP32-S3 (Arduino)     │◀───────▶│ 4G 模块  │◀──────▶│  Node.js 服务端        │◀─────────▶│  浏览器看板  │
│ (BLE 外设)   │          │  · BLE Client(读 BMS)   │  串口   │ (透传)  │        │  server.js + bms-parser│           │ dashboard   │
└──────────────┘          │  · BLE Relay Server       │         └──────────┘        │  + SQLite + HA Discovery│           └──────────────┘
                          │    (供手机 App 中继)      │                                                  │
                          │  · WiFi AP + Web 配置页   │                                                  ▼
                          └──────────────────────────┘                                           ┌────────────────┐
                              ▲                                                                   │ Home Assistant │
                              │ HTTP                                                              │  (MQTT 自动发现)│
                          ┌───┴────────┐                                                          └────────────────┘
                          │ 手机/浏览器 │
                          └────────────┘
```

**三层职责切分:**

- **采集层(ESP32-S3)**:BLE Client 主动连接 JK BMS,订阅 notify,解析 0x01/0x02/0x03 帧;同时对外提供 BLE GATT Relay,使官方手机 App 仍可并行接入。WiFi AP 提供本地配置页,串口 1 与 4G 模块双向通信。
- **传输层(4G + MQTT)**:ESP32 将 BMS 原始帧压缩为 `b:r,<hex>` 文本,通过 UART 发给 4G 模块透传至 MQTT Broker;反向指令由服务端发往 `R` 主题,4G 模块通过 UART 回送给 ESP32 执行。
- **服务层(Node.js)**:订阅 MQTT `T` 主题,解析后入库 SQLite,通过 WebSocket 实时推送前端;提供 REST API 查询历史/告警/轨迹;同时发布 HA Discovery 配置和实时数据到 HA。

---

## 3. 目录结构

```
jk-4g-ad10/
├── Node-RED/                       # 服务端(Node.js)
│   ├── server.js                   # 主服务:HTTP+WS+MQTT+SQLite+业务逻辑(1118 行)
│   ├── bms-parser.js               # JK BMS 原始帧解析器 + 文本消息分发器(291 行)
│   ├── dashboard.html              # 单页前端看板(Chart.js + Leaflet,~3843 行)
│   ├── package.json                # npm 依赖与脚本
│   ├── Dockerfile                  # node:18-alpine 镜像构建
│   └── docker-compose.yml          # 容器编排 + 环境变量配置
└── esp32s3-arduino/                # 固件(Arduino C++)
    ├── esp32s3-arduino.ino         # 主程序:BLE、解析、WiFi、串口、自动均衡(1275 行)
    ├── jk_bms_nimble_relay.h/.cpp  # BLE GATT Relay Server(单例,含白名单)
    └── web_manager.h/.cpp          # 本地 HTTP 配置服务 + 内嵌 HTML 页面
```

---

## 4. 核心模块职责

### 4.1 ESP32-S3 固件

#### 4.1.1 `esp32s3-arduino.ino`(主入口)

- **BLE Client**:扫描指定 MAC 的 JK BMS,连接 `ffe0` 服务、订阅 `ffe1` 特征值 notify。
- **帧接收与解析**:`notifyCB` 拼帧 → `parseBmsLight()`(轻量,后台用)/ `parseBmsFull()`(完整,AP 有手机连接触发)。
- **BLE Relay Server**:开机 3 秒后自动启动 `JkBmsNimbleRelay`,模拟 JK-BMS GATT 服务供手机 App 中继接入。
- **WiFi AP**:AP 模式 + 省电(beacon 间隔 1000ms、modem 休眠),BLE 稳定连接 10 分钟后自动关闭 WiFi 降温。
- **串口 1 双向桥**:接收 4G 模块/网页指令(`handleSERIAL1Data`),定时把 BMS 原始帧压缩后回送(`sendRawFrameToSERIAL1`)。
- **自动均衡**:每 3 秒判断充电/静态状态与平均单体电压,向寄存器 `0x1F` 写入开/关命令。
- **寄存器写**:`writeRegister()` 构造 20 字节 JK 协议帧下发开关指令。
- **持久化**:NVS(Preferences)保存 MAC、AP 配置、白名单、自动均衡阈值、发送频率、中继永久模式。

#### 4.1.2 `jk_bms_nimble_relay.{h,cpp}`(BLE 中继)

- 单例 `JkBmsNimbleRelay`,提供与 JK-BMS 一致的 GATT 服务(`ffe0`/`ffe1`)。
- **白名单**:可选,支持自动学习(首个连接设备自动入单后关闭学习)。
- **CCCD 缓存**:手机订阅前缓存最后一帧 BMS 数据,订阅后立即下发,避免数据空洞。
- 回调:`write_callback_`(手机指令转发)、`connect/disconnect_callback_`、`autolearn_changed_callback_`。

#### 4.1.3 `web_manager.{h,cpp}`(本地配置服务)

- 内嵌 `INDEX_HTML`(配 MAC、查状态、控中继、控开关、白名单、AP 配置、自动均衡阈值)。
- HTTP 路由(见 [§8.3](#83-esp32-http-路由))。
- `handleStatus` 输出完整 BMS 实时数据 JSON(电压、SOC、温度、单体、密码、RSSI 等)。

### 4.2 Node.js 服务端

#### 4.2.1 `bms-parser.js`(协议解析层)

- `hexToBytes()` 支持 `!n!` 连零压缩还原(ESP32 端的压缩格式)。
- `get16/get32/getS16/getS32/countBits` 等小端字节读取工具。
- `parseBMSRaw(hex)`:校验帧头 `55 AA EB 90` 与累加和 CRC,按帧类型分发:
  - `parseJK01Settings(b)`:0x01 设置帧 → 充/放/均衡开关、额定容量。
  - `parseJK02CellInfo(b)`:0x02 电芯信息帧 → 单体电压/内阻、总压、电流、温度、SOC、SOH、运行时长、错误码、均衡电流、加热等;自动判定 24S/32S。
- `parseTextMessage(txt)`:统一文本消息分发,识别 `gps:`/`lbs:`/`b:r,`/`bms:raw,`/`relay:on|off`/`relaystatus:`/`switch:`/`sendfreq:` 等多种格式。

#### 4.2.2 `server.js`(业务服务层)

职责模块:

| 子系统 | 说明 |
|---|---|
| **配置加载** | 从环境变量读取 MQTT、端口、HA 前缀;启动时从 `app_settings` 表加载里程基数、学习开关、校准容量、验证码等 |
| **MQTT 收发** | 订阅 `T` 主题接收设备上报,解析后分发到 `handleBMSData/handleGPSData`;控制指令通过 `R` 主题下发 |
| **数据落库** | BMS、GPS、充放电周期、告警、学习记录全部写入 SQLite |
| **充放电周期监控** | `monitorChargeCycle`:电流阈值 ±0.5A 判定充电/放电/静置,自动开闭周期记录并累计充/放容量 |
| **里程学习** | `updateRangeLearning` + `calculateLearnedFactor`:满充后追踪放电,结合 GPS 轨迹(haversine 距离)计算 km/Ah,加权(70/30)更新基数 |
| **容量校准学习** | `updateCapacityLearning`:同上思路,用满充到再次充电间消耗的 Ah 校准总容量 |
| **告警检测** | `checkAlarms`:单体过/欠压、压差、温度、SOC 阈值告警,5 分钟去重 |
| **HA 集成** | `publishHADiscovery`:发布 17 类传感器 + 32 路单体电压的 MQTT Discovery 配置;`publishHAMetrics/publishHAGPS`:实时数据上报 |
| **REST API** | 见 [§8.1](#81-nodejs-rest-api) |
| **WebSocket** | `/ws/bms` 路径,连接即下发当前数据,后续 BMS/GPS/开关状态变更实时广播 |
| **地理工具** | `wgs84ToGcj02`、`haversine`、`formatTrackData`:坐标系转换与轨迹距离计算 |

#### 4.2.3 `dashboard.html`(前端看板)

单文件、单页应用(`page-dashboard`),通过 JS 卡片显隐切换视图:

- **依赖**:Chart.js(图表)、Leaflet(地图轨迹)。
- **核心卡片**:总览 SOC/电压/电流/功率、单体电压网格、温度、电流详情(可展开)、告警查询、轨迹地图(WGS84→GCJ02 转换)、设置(里程基数/容量校准/验证码/发送频率/告警阈值)。
- **实时通道**:`connectWS()` 建立 WebSocket,收到数据后 `updateDashboard(d)` 全量刷新。
- **历史查询**:REST API 拉取历史曲线、单体历史、充放电周期、告警、轨迹。
- **手势**:`touchStart/End` 检测左右滑动切换页面(`PAGE_ORDER`)。
- **验证码保护**:`verifyEnabled` 开启时,开关操作需先校验 4 位数字码,5 分钟 TTL。

---

## 5. 关键类与函数说明

### 5.1 ESP32 端

| 符号 | 位置 | 作用 |
|---|---|---|
| `setup()` / `loop()` | `esp32s3-arduino.ino` | 初始化与主循环(100ms 节拍) |
| `notifyCB()` | `esp32s3-arduino.ino` | BLE notify 回调,拼帧 + 中继给手机 + 触发解析 |
| `parseBmsLight()` | `esp32s3-arduino.ino` | 轻量解析(电流/平均电压/MOS),CPU 占用约为完整解析的 1/10 |
| `parseBmsFull()` | `esp32s3-arduino.ino` | 完整解析(所有单体、温度、SOC、密码等),仅 AP 有连接时启用 |
| `writeRegister(addr,val,len)` | `esp32s3-arduino.ino` | 构造 20 字节 JK 写寄存器帧(`AA 55 90 EB addr len …` + 累加和 CRC) |
| `sendRawFrameToSERIAL1()` | `esp32s3-arduino.ino` | 将 `lastRawFrame` 压缩为 `b:r,<hex>` 发往串口 1(连零≥2 用 `!n!`) |
| `handleSERIAL1Data(data)` | `esp32s3-arduino.ino` | 解析串口指令:`sendfreq`/`getblestatus`/`relayon/off`/`chargeon/off` 等 |
| `startRelay(permanent)` / `stopRelay()` | `esp32s3-arduino.ino` | BLE 中继启停 + NVS 持久化永久模式 |
| `loadApConfigFromPrefs()` / `saveApConfigToPrefs()` | `esp32s3-arduino.ino` | AP SSID/密码 NVS 管理 |
| `loadAutoBalanceFromPrefs()` / `saveAutoBalanceToPrefs()` | `esp32s3-arduino.ino` | 自动均衡阈值 NVS 管理 |
| `class JkBmsNimbleRelay` | `jk_bms_nimble_relay.h` | BLE GATT Relay Server 单例 |
| `JkBmsNimbleRelay::init/begin/stop` | `jk_bms_nimble_relay.cpp` | GATT 服务创建、广播启停 |
| `JkBmsNimbleRelay::notify_bms_data()` | `jk_bms_nimble_relay.cpp` | 把 BMS notify 数据中继给手机(缓存若 CCCD 未启用) |
| `RelayServerCallbacks::onConnect` | `jk_bms_nimble_relay.cpp` | 白名单校验 + 自动学习 + 拒绝非法连接 |
| `RelayCharCallbacks::onSubscribe` | `jk_bms_nimble_relay.cpp` | CCCD 启用时推送缓存帧 |
| `handleStatus()` | `web_manager.cpp` | 输出 BMS + 开关 + 自动均衡 + RSSI 的综合 JSON |
| `handleConnect/Disconnect` | `web_manager.cpp` | BLE 连接管理 + MAC 持久化 |
| `handleBmsSwitch()` | `web_manager.cpp` | HTTP 触发充/放/均衡开关(经 `writeRegister`) |
| `handleAutoBalance/AutoBalanceVolt` | `web_manager.cpp` | 自动均衡开关与阈值配置 |
| `enum ConnState` | `web_manager.h` | BLE 连接状态机:`IDLE/SCANNING/CONNECTING/CONNECTED/DISCONNECTED` |
| `RELAY_TIMEOUT` | `web_manager.h` | 中继非永久模式超时 57000ms |

### 5.2 Node.js 端

| 符号 | 位置 | 作用 |
|---|---|---|
| `config` | `server.js` | 环境变量配置(PORT/MQTT_*/HA_DISCOVERY_PREFIX) |
| `initDB()` | `server.js` | 创建 6 张表 + 4 个时间索引 |
| `loadAppSettings()` | `server.js` | 从 `app_settings` 加载运行时可调参数 |
| `mqttClient.on('message')` | `server.js` | 消息总入口,按 `parsed.type` 路由 |
| `handleBMSData(data)` | `server.js` | BMS 数据落库 + 派生计算(max/min/avg/delta/power/SOC 重算) + 触发周期/告警/HA/学习/广播 |
| `handleGPSData(data,type)` | `server.js` | GPS/LBS 落库 + HA 上报 + WS 广播 |
| `monitorChargeCycle(data)` | `server.js` | 充放电周期识别与累计 |
| `updateRangeLearning(data)` / `calculateLearnedFactor()` | `server.js` | 里程基数自动学习 |
| `updateCapacityLearning(data)` | `server.js` | 电池容量校准学习 |
| `checkAlarms(data)` / `addAlarm(level,msg)` | `server.js` | 告警检测 + 5 分钟去重入库 |
| `publishHADiscovery()` | `server.js` | HA MQTT 自动发现配置(17 传感器 + 32 单体) |
| `publishHAMetrics/publishHAGPS` | `server.js` | HA 实时数据上报 |
| `enrichBMSRow(row)` | `server.js` | 数据库行补全衍生字段(max/min/avg/delta/power) |
| `wgs84ToGcj02/_transformLat/_transformLng` | `server.js` | WGS84→GCJ02 坐标转换(国内地图对齐) |
| `haversine(lat1,lon1,lat2,lon2)` | `server.js` | 球面距离(km) |
| `formatTrackData(rows)` | `server.js` | 轨迹数据格式化(含 GCJ02 坐标) |
| `parseTextMessage(txt)` | `bms-parser.js` | 文本消息类型识别与分发 |
| `parseBMSRaw(hex)` | `bms-parser.js` | 原始帧入口(CRC 校验 + 类型分发) |
| `parseJK01Settings(b)` | `bms-parser.js` | 0x01 设置帧解析 |
| `parseJK02CellInfo(b)` | `bms-parser.js` | 0x02 电芯信息帧解析(24S/32S 自适应) |
| `hexToBytes(hex)` | `bms-parser.js` | 支持 `!n!` 连零压缩的 hex→bytes |
| `get16/get32/getS16/getS32/countBits` | `bms-parser.js` | 小端字节读取与位计数工具 |

---

## 6. 数据流与通信协议

### 6.1 JK BMS BLE 协议要点

- 帧头:`55 AA EB 90`,帧长度可达 300 字节。
- 帧类型(偏移 4):
  - `0x01` 设置帧:开关状态(充 118 / 放 122 / 均衡 126)、额定容量(偏移 130,u32 × 0.001 Ah)。
  - `0x02` 电芯信息帧:单体电压(偏移 6 起,u16 × 0.001 V)、位图(偏移 54/70)、平均电压(58/74)、总压(118)、电流(126,有符号)、温度(130/132)、MOS 温度、SOC(141)、剩余容量(142)、额定容量(146)、循环数(150)、SOH(158)、运行时长(162)、开关(166/167/169)、加热(32S 版本)。
  - `0x03` 设备信息帧:设备密码(偏移 62)、设置密码(偏移 118)。
- CRC:整帧累加和取低 8 位,置于末字节。
- 24S/32S 自动识别:基于位图计数与平均电压有效性(`2.0–5.0V` 区间)综合判定,32S 时字段偏移 +32。

### 6.2 ESP32 ↔ 4G/网页 串口文本协议(UART1,115200)

| 方向 | 文本示例 | 含义 |
|---|---|---|
| ESP→外 | `b:r,55aaeb90...!5!...` | 压缩后的 BMS 原始帧(连零≥2 用 `!n!`) |
| ESP→外 | `b:error,not connected` | 错误上报 |
| ESP→外 | `relaystatus:on,1,0,permanent` | 中继状态查询响应 |
| ESP→外 | `switch:charge:on` | 开关指令执行结果 |
| ESP→外 | `sendfreq:current=6000,static=60000` | 发送频率查询响应 |
| 外→ESP | `sendfreq,current,5000` | 设置有电流时发送间隔(ms,≥500) |
| 外→ESP | `sendfreq,static,30000` | 设置无电流时发送间隔(ms,≥1000) |
| 外→ESP | `relayon` / `relayonpermanent` / `relayoff` | 中继启停 |
| 外→ESP | `chargeon/chargeoff/dischargeon/dischargeoff/balanceon/balanceoff` | BMS 开关控制 |
| 外→ESP | `getblestatus` / `getrelaystatus` | 状态查询 |

### 6.3 MQTT 主题

| 主题 | 方向 | 内容 |
|---|---|---|
| `T`(可配) | 设备→服务 | ESP 上报的文本消息(BMS/GPS/relay/switch/sendfreq) |
| `R`(可配) | 服务→设备 | 控制指令(同串口文本协议) |
| `homeassistant/sensor/bms_*/config` | 服务→HA | HA Discovery 配置(retain) |
| `jk_bms/bms_*` | 服务→HA | BMS 实时数据 |
| `jk_bms/gps_*` | 服务→HA | GPS 实时数据 |

### 6.4 GPS 数据格式

- `gps:<lon>,<lat>,<speed>` — 标准 GPS 定位
- `lbs:<lon>,<lat>` — LBS 基站定位
- `<lon>_<lat>` — 简化定位(jzdw)
- 无效定位(`lon<=0` 或 `lat<=0`)被丢弃

---

## 7. 数据库设计

SQLite 数据库 `./data/bms.db`,共 6 张表 + 4 个索引:

| 表 | 主键 | 关键字段 | 用途 |
|---|---|---|---|
| `bms_data` | id | ts、totalVoltage、current、power、soc、soh、capRemain、capNominal、cellVoltages(JSON)、cellResist(JSON)、chargeMOS、dischargeMOS、balancerOn、errors 等 | BMS 实时数据时序记录 |
| `gps_data` | id | ts、type(gps/jzdw)、lon、lat、speed、fix | GPS 轨迹点 |
| `charge_cycles` | id | startTime、endTime、startSOC、endSOC、startCap、endCap、totalCharge、totalDischarge、status | 充放电周期 |
| `alarms` | id | ts、level(critical/warning/info)、message | 告警记录(5 分钟去重) |
| `app_settings` | key | key、value | 运行时可调参数(里程基数、学习开关、验证码等) |
| `range_learning` | id | ts、startTs、endTs、distance、capUsed、learnedFactor、oldFactor、newFactor | 里程学习历史 |

**索引**:`idx_bms_data_ts`、`idx_gps_data_ts`、`idx_alarms_ts`、`idx_charge_cycles_start`(加速时间范围查询)。

---

## 8. REST API 与 WebSocket

### 8.1 Node.js REST API

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/api/bms/current` | 当前 BMS 数据(内存优先,回退 DB) |
| GET | `/api/bms/latest` | DB 最新一条 |
| GET | `/api/bms/history?hours=24&limit=500` | 历史曲线(最大 720h/5000 条) |
| GET | `/api/bms/cells/history?hours=6&limit=500` | 单体电压历史 |
| GET | `/api/track?hours=72&type=gps\|jzdw` | GPS 轨迹(含 GCJ02 坐标) |
| GET | `/api/track/dates?hours=72` | 按日聚合轨迹与里程 |
| GET | `/api/charge-cycles?days=30` | 充放电周期 |
| GET | `/api/alarms?hours=24&level=critical` | 告警查询 |
| POST | `/api/bms/switch` | 控制开关 `{type,enabled}`(charge/discharge/balance/relay) |
| GET/POST | `/api/bms/sendfreq` | 查询/设置 BMS 原始帧发送频率 |
| GET/POST | `/api/range/config` | 里程基数与自动学习配置 |
| GET/POST | `/api/capacity/config` | 容量校准配置与重置 |
| GET/POST | `/api/verify/config` | 验证码开关与设置 |
| POST | `/api/verify/check` | 验证码校验 |
| GET | `/api/health` | 健康检查(MQTT 状态、WS 客户端数) |

### 8.2 WebSocket

- 路径:`/ws/bms`
- 行为:连接即推送 `currentBMSData`;后续 BMS/GPS/开关/中继状态变更实时广播。

### 8.3 ESP32 HTTP 路由

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/` | 配置页 HTML |
| GET | `/status` | 综合状态 JSON(BMS + 开关 + 自动均衡 + RSSI) |
| POST | `/connect` | 连接指定 MAC 的 BMS |
| POST | `/disconnect` | 断开 BLE(2 分钟后自动重连) |
| ANY | `/relay/status` | 中继状态 + 白名单 |
| POST | `/relay/on` / `/relay/off` | 中继启停 |
| ANY | `/relay/name` | 中继设备名 |
| POST | `/relay/whitelist/{enable,autolearn,add,remove,addcurrent}` | 白名单管理 |
| GET | `/ap/status` / POST `/ap/config` | AP 配置 |
| POST | `/bms/switch` | BMS 开关控制 |
| POST | `/bms/request/deviceinfo` | 请求 0x03 设备信息帧 |
| POST | `/bms/auto_balance` / `/bms/auto_balance/volt` | 自动均衡配置 |

---

## 9. 依赖关系

### 9.1 Node.js 端(`package.json`)

| 依赖 | 版本 | 作用 |
|---|---|---|
| `express` | ^4.18.2 | HTTP 服务与静态文件 |
| `mqtt` | ^5.3.4 | MQTT 客户端 |
| `sqlite3` | ^5.1.7 | SQLite 驱动 |
| `ws` | ^8.16.0 | WebSocket 服务 |

### 9.2 前端(CDN)

| 库 | 版本 | 作用 |
|---|---|---|
| Chart.js | 4.4.0 | 趋势/单体/温度图表 |
| Leaflet | 1.9.4 | 轨迹地图 |

### 9.3 ESP32 端(Arduino 库)

| 库 | 作用 |
|---|---|
| `NimBLEDevice` | BLE Client + Server(轻量,优于原生 BLEDevice) |
| `WiFi` / `WebServer` | AP 模式 + HTTP 配置 |
| `ArduinoJson` | JSON 序列化/反序列化 |
| `Preferences` | NVS 键值持久化 |
| `esp_wifi.h` | WiFi 底层(beacon 间隔、PS 模式) |

### 9.4 部署依赖

- Docker / Docker Compose(服务端)
- MQTT Broker(如 Mosquitto,地址由 `MQTT_HOST` 指定)
- Home Assistant(可选,用于集成)

### 9.5 模块间依赖图

```
dashboard.html ──HTTP/WS──▶ server.js ──MQTT──▶ 4G ──UART──▶ esp32s3-arduino.ino ──BLE──▶ JK BMS
                               │                                              │
                               ├── bms-parser.js (解析)                       ├── jk_bms_nimble_relay (BLE 中继)
                               ├── sqlite3 (存储)                             └── web_manager (本地配置)
                               └── mqtt → Home Assistant
```

---

## 10. 项目运行方式

### 10.1 服务端(Node-RED)

#### 方式一:Docker Compose(推荐)

1. 修改 [docker-compose.yml](file:///c:/Users/wenwu/Desktop/jk-4g-ad10/Node-RED/docker-compose.yml) 中的环境变量(MQTT 地址/账号/主题)。
2. 启动:
   ```bash
   cd Node-RED
   docker compose up -d --build
   ```
3. 访问看板:`http://<服务器IP>:1880/dashboard.html`

#### 方式二:本地 Node 直接运行

```bash
cd Node-RED
npm install
# 通过环境变量配置(参考 docker-compose.yml)
set MQTT_HOST=127.0.0.1
set MQTT_PORT=1883
set MQTT_TOPIC=T
set PORT=1880
npm start          # 等价于 node server.js
```

#### 关键环境变量

| 变量 | 默认 | 说明 |
|---|---|---|
| `PORT` | 1880 | HTTP/WS 端口 |
| `MQTT_HOST` | 127.0.0.1 | MQTT Broker 地址 |
| `MQTT_PORT` | 1883 | MQTT 端口 |
| `MQTT_USERNAME` / `MQTT_PASSWORD` | — | MQTT 认证 |
| `MQTT_TOPIC` | T | 设备上报主题 |
| `MQTT_CONTROL_TOPIC` | R | 控制下发主题 |
| `HA_DISCOVERY_PREFIX` | homeassistant | HA 发现前缀 |

### 10.2 ESP32-S3 固件

1. 使用 Arduino IDE / PlatformIO 打开 [esp32s3-arduino.ino](file:///c:/Users/wenwu/Desktop/jk-4g-ad10/esp32s3-arduino/esp32s3-arduino.ino)。
2. 安装依赖库:NimBLEDevice、ArduinoJson、Preferences(WebServer、WiFi 内置)。
3. 开发板选 "ESP32S3 Dev Module",编译上传。
4. 上电后:
   - WiFi AP 默认 SSID `JKBMS` / 密码 `12345678`(可通过 AP 配置页修改)。
   - 浏览器连接 `http://192.168.4.1` 输入 JK BMS 的 BLE MAC 地址建立连接。
   - 开机 3 秒后自动启动 BLE 中继(57 秒超时,可设为永久模式)。
5. 配置 4G 模块:将 UART1(TX=13、RX=12)与 4G 模块串口对接,4G 模块设置为 MQTT 透传模式,主题与服务端一致(`T`/`R`)。

### 10.3 Home Assistant 集成

服务端启动并连上 MQTT Broker 后,自动发布 HA Discovery 配置,HA 中将出现 `JK BMS` 设备及 17 类传感器 + 32 路单体电压。

---

## 11. 关键设计要点

### 11.1 双解析策略(ESP32)

- `parseBmsLight()`:后台常驻,只解析自动均衡所需的电流/平均电压/MOS,CPU 占用约为完整解析的 1/10。
- `parseBmsFull()`:仅当 `WiFi.softAPgetStationNum() > 0`(有手机连 AP)时启用,降低无谓 CPU 开销。
- 主循环 `delay(100)`(从 10ms 调整),CPU 空闲率约 90%。

### 11.2 BLE 中继 + 白名单

- ESP32 同时充当 BLE Client(连 BMS)和 BLE Server(供手机 App 中继),实现"App 与远程监控并行"。
- 白名单避免陌生设备占用中继;自动学习模式让首个连接设备自动入单后关闭,兼顾便利与安全。
- CCCD 缓存机制确保手机订阅瞬间即有数据。

### 11.3 功耗优化

- WiFi AP beacon 间隔 100ms → 1000ms,启用 `WIFI_PS_MIN_MODEM`。
- BLE 稳定连接 10 分钟后自动关闭 WiFi(节省 ~30mA),BLE 断线自动恢复。
- BLE 扫描占空比 20%(间隔 500 / 窗口 100)。

### 11.4 里程与容量自适应学习

- **里程基数**:满充(SOC≥99% 且充电中)开始追踪,再次充电时结合 GPS 轨迹距离与消耗 Ah 计算 km/Ah,70/30 加权平滑更新。
- **容量校准**:同思路追踪满充到再次充电期间的放电量,作为实际容量校准 `calibratedCapacity`,并据此重算 SOC。

### 11.5 SOC 重算逻辑

服务端优先使用 `0x01` 帧的额定容量,再叠加容量校准值,按 `capRemain / effectiveCapNominal × 100` 重算 SOC,避免 BMS 本地 SOC 漂移。

### 11.6 坐标系处理

GPS 数据以 WGS84 入库,API 输出时通过 `wgs84ToGcj02` 转为 GCJ02,直接在国内地图(高德/腾讯)上对齐显示。

### 11.7 告警去重

`addAlarm` 查询 5 分钟内同消息是否已存在,避免电芯电压抖动导致告警刷屏。

### 11.8 验证码保护

开关操作可启用 4 位数字验证码,前端校验成功后 5 分钟 TTL 内免再次输入,平衡安全与便利。

---

## 附录:JK BMS 寄存器速查

| 地址 | 含义 | 长度 |
|---|---|---|
| `0x1D` | 充电 MOS 开关 | 4 字节 |
| `0x1E` | 放电 MOS 开关 | 4 字节 |
| `0x1F` | 均衡开关 | 4 字节 |
| `0x96` | 请求 0x02 电池数据帧 | — |
| `0x97` | 请求 0x01/0x03 设置/设备信息帧 | — |

> 寄存器写帧格式:`AA 55 90 EB <addr> <len> <val 4B> … <CRC>`,共 20 字节,CRC 为前 19 字节累加和低 8 位。
