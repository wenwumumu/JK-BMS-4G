#include "web_manager.h"
#include <WiFi.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <esp_wifi.h>
#include <NimBLEDevice.h>
#include "jk_bms_nimble_relay.h"

extern Preferences prefs;
extern String apSSID;
extern String apPassword;
extern bool apPasswordChanged;
extern const char* DEFAULT_SSID;
extern const char* DEFAULT_PASSWORD;
extern JkBmsNimbleRelay bmsRelay;
extern bool relayEnabled;
extern unsigned long relayStartTime;
extern bool relayPermanent;
extern String relayDeviceName;
extern bool whitelistEnabled;
extern bool whitelistAutoLearn;

extern std::string targetMAC;
extern bool connected;
extern const NimBLEAdvertisedDevice* advDevice;
extern bool doConnect;
extern bool wantConnection;
extern unsigned long lastScanTime;
extern bool isManualDisconnect;
extern unsigned long disconnectTime;
extern bool bmsChargeOn;
extern bool bmsDischargeOn;
extern bool bmsBalanceOn;
extern bool bmsSwitchValid;
extern float bmsCurrent;
extern bool bmsDataValid;
extern float bmsCellMax;
extern float bmsCellMin;
extern float bmsCellAvg;
extern float bmsCellDelta;
extern float bmsTotalVoltage;
extern uint8_t bmsSoc;
extern float bmsTemp1;
extern float bmsTemp2;
extern float bmsMosTemp;
extern float bmsCapNominal;
extern String bmsDevicePwd;
extern String bmsSetupPwd;
extern float bmsCellVoltages[32];
extern uint8_t bmsCellCount;

extern bool autoBalanceCharge;
extern float autoBalanceChargeVolt;
extern bool autoBalanceStatic;
extern float autoBalanceStaticVolt;
extern bool forceAutoBalanceCheck;
extern int bmsRssi;
extern int relayRssi;
void saveAutoBalanceToPrefs();

const char* stateStr();

void loadWhitelistFromPrefs();
void saveWhitelistToPrefs();
void loadApConfigFromPrefs();
void saveApConfigToPrefs();
void startRelay(bool permanent);
void stopRelay();
void writeRegister(uint8_t address, uint32_t value, uint8_t length);

const char INDEX_HTML[] PROGMEM = R"===(
<!DOCTYPE html>
<html lang="zh">
<head>
  <meta charset="UTF-8">
  <meta name="viewport" content="width=device-width, initial-scale=1.0, maximum-scale=1.0, minimum-scale=1.0, user-scalable=no">
  <meta name="apple-mobile-web-app-capable" content="yes">
  <meta name="mobile-web-app-capable" content="yes">
  <title>JK-BMS 连接</title>
  <style>
    html { -webkit-text-size-adjust: 100%; -ms-text-size-adjust: 100%; touch-action: manipulation; }
    * { box-sizing: border-box; margin: 0; padding: 0; touch-action: manipulation; -webkit-tap-highlight-color: transparent; -webkit-user-select: none; user-select: none; }
    body { font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif; background: #0f1117; color: #e2e8f0; min-height: 100vh; padding: 20px; touch-action: manipulation; -webkit-user-drag: none; -webkit-overflow-scrolling: touch; overflow-y: auto; }
    h1 { text-align: center; font-size: 1.2rem; margin-bottom: 16px; color: #7dd3fc; letter-spacing: 0.05em; }
    .panel { background: #1e2130; border: 1px solid #2d3148; border-radius: 12px; padding: 18px 20px; max-width: 760px; margin: 0 auto; }
    .row { display: flex; gap: 10px; align-items: center; flex-wrap: wrap; }
    label { font-size: 0.85rem; color: #94a3b8; white-space: nowrap; }
    .mac-input { flex: 1; min-width: 220px; background: #0f1117; border: 1px solid #3b4268; border-radius: 8px; color: #e2e8f0; padding: 8px 12px; font-family: monospace; font-size: 0.95rem; outline: none; -webkit-user-select: text; user-select: text; }
    .mac-input:focus { border-color: #7dd3fc; }
    .btn { padding: 8px 18px; border-radius: 8px; border: none; cursor: pointer; font-size: 0.85rem; font-weight: 600; transition: opacity .15s; }
    .btn:hover { opacity: .85; }
    .btn-connect { background: #2563eb; color: #fff; }
    .btn-disconnect { background: #475569; color: #fff; }
    .status { display: flex; align-items: center; gap: 10px; margin-top: 12px; }
    .badge { display: inline-flex; align-items: center; gap: 6px; padding: 4px 12px; border-radius: 20px; font-size: 0.8rem; font-weight: 700; }
    .badge::before { content: ''; width: 8px; height: 8px; border-radius: 50%; background: currentColor; }
    .badge-idle { background: #1e293b; color: #64748b; }
    .badge-scanning { background: #1e3a5f; color: #7dd3fc; }
    .badge-connecting { background: #2d2210; color: #fbbf24; }
    .badge-connected { background: #14281e; color: #4ade80; }
    .badge-disconnected { background: #2d1515; color: #f87171; }
    .status-mac { font-family: monospace; font-size: 0.82rem; color: #94a3b8; word-break: break-all; }
    .divider { height: 1px; background: #2d3148; margin: 16px 0; }
    .relay-row { display: flex; gap: 8px; align-items: center; flex-wrap: wrap; }
    .relay-name-input { flex: 1; min-width: 160px; background: #0f1117; border: 1px solid #3b4268; border-radius: 8px; color: #e2e8f0; padding: 8px 12px; font-size: 0.9rem; outline: none; -webkit-user-select: text; user-select: text; }
    .relay-name-input:focus { border-color: #7dd3fc; }
    .btn-relay-on { background: #059669; color: #fff; }
    .btn-relay-off { background: #dc2626; color: #fff; }
    .btn-relay-save { background: #0891b2; color: #fff; }
    .relay-status { margin-top: 10px; display: flex; align-items: center; gap: 10px; flex-wrap: wrap; font-size: 0.85rem; }
    .relay-status span { color: #94a3b8; }
    .relay-status b { color: #e2e8f0; font-weight: 600; }
    /* ── 滑动开关样式 ── */
    .switch { position: relative; display: inline-block; width: 46px; height: 26px; vertical-align: middle; flex-shrink: 0; }
    .switch input { opacity: 0; width: 0; height: 0; position: absolute; }
    .slider { position: absolute; cursor: pointer; top: 0; left: 0; right: 0; bottom: 0; background: #475569; border-radius: 26px; transition: background .25s; }
    .slider::before { content: ''; position: absolute; height: 20px; width: 20px; left: 3px; bottom: 3px; background: #fff; border-radius: 50%; transition: transform .25s; }
    .switch input:checked + .slider { background: #10b981; }
    .switch input:checked + .slider::before { transform: translateX(20px); }
    .switch input:disabled + .slider { background: #2d3148; cursor: not-allowed; opacity: 0.5; }
    .switch input:disabled:checked + .slider { background: #064e3b; }
    .switch-item { display: inline-flex; align-items: center; gap: 8px; font-size: 0.9rem; color: #e2e8f0; white-space: nowrap; }
    /* ── BMS 数据卡片 ── */
    .bms-grid { display: grid; grid-template-columns: repeat(5, 1fr); gap: 6px; margin-bottom: 4px; }
    .bms-card { background: #0f1117; border: 1px solid #2d3148; border-radius: 6px; padding: 6px 4px; text-align: center; }
    .bms-card .label { font-size: 0.65rem; color: #64748b; margin-bottom: 2px; }
    .bms-card .value { font-size: 0.95rem; font-weight: 700; color: #e2e8f0; font-family: monospace; }
    .bms-card .unit { font-size: 0.6rem; color: #64748b; margin-left: 1px; }
    .bms-card.highlight .value { color: #7dd3fc; }
    .bms-card.warn .value { color: #fbbf24; }
    .bms-card.danger .value { color: #f87171; }
    .bms-card.good .value { color: #4ade80; }
    .bms-pwd-row { display: grid; grid-template-columns: repeat(2, 1fr); gap: 6px; }
    /* ── 单体电压弹出层 ── */
    .modal-overlay { position: fixed; top: 0; left: 0; width: 100%; height: 100%; background: rgba(0,0,0,0.6); z-index: 1000; display: none; justify-content: center; align-items: center; }
    .modal-content { background: #1e2130; border: 1px solid #2d3148; border-radius: 12px; padding: 20px; max-width: 380px; width: 90%; max-height: 80vh; overflow-y: auto; }
    .modal-header { display: flex; justify-content: space-between; align-items: center; margin-bottom: 16px; }
    .modal-title { font-size: 1rem; font-weight: 600; color: #7dd3fc; }
    .modal-close { background: #475569; color: #fff; border: none; border-radius: 6px; padding: 6px 12px; font-size: 0.85rem; cursor: pointer; }
    .modal-close:hover { background: #64748b; }
    .cell-grid { display: grid; grid-template-columns: repeat(5, 1fr); gap: 6px; }
    .cell-item { background: #0f1117; border: 1px solid #2d3148; border-radius: 6px; padding: 8px 4px; text-align: center; }
    .cell-item .num { font-size: 0.7rem; color: #64748b; margin-bottom: 2px; }
    .cell-item .volt { font-size: 0.85rem; font-weight: 700; color: #e2e8f0; font-family: monospace; }
    .cell-item.max .volt { color: #4ade80; }
    .cell-item.min .volt { color: #f87171; }
    .clickable { cursor: pointer; transition: background .15s; }
    .clickable:hover { background: #2d3148; }
  </style>
</head>
<body>

<div style="display:flex;align-items:baseline;justify-content:space-between;margin-bottom:14px;">
  <h1 style="margin:0;">JK-BMS 连接</h1>
  <span id="bmsRssiInfo" style="font-size:0.82rem;color:#64748b;">BMS信号: 待连接</span>
</div>
<div class="panel">

  <div id="mainSection">
    <div id="mainSuccessTip" style="display: none; margin-bottom: 14px; padding: 10px 14px; background: rgba(74, 222, 128, 0.1); border: 1px solid #4ade80; border-radius: 6px; color: #4ade80; font-size: 0.85rem; font-weight: 600;">
      ✓ 保存成功！欢迎使用管理页面。
    </div>
    <div class="row">
      <label>BMS 蓝牙 MAC：</label>
      <input id="macInput" class="mac-input" type="text" placeholder="例：c8:47:80:40:af:e4" spellcheck="false"
             oninput="formatMacInput(this)">
      <button class="btn btn-connect" onclick="doConnect()">连接</button>
      <button class="btn btn-disconnect" onclick="doDisconnect()">断开</button>
    </div>
    <div class="status">
      <span id="stateBadge" class="badge badge-idle">空闲</span>
      <span id="stateMac" class="status-mac"></span>
    </div>

    <div class="divider"></div>

    <div>
      <div style="display:flex;justify-content:space-between;align-items:center;margin-bottom:10px;">
        <div id="bmsTitle" onclick="toggleBmsPwd()" style="font-size: 0.9rem; font-weight: 600; color: #7dd3fc; cursor: pointer; user-select: none;">电池信息 <span id="bmsPwdToggle" style="font-size: 0.7rem; color: #64748b;">▸</span></div>
        <button class="btn" style="background:#0f1117;border:1px solid #3b4268;color:#7dd3fc;padding:4px 10px;font-size:0.75rem;" onclick="showCellVoltages()">单体详情</button>
      </div>
      <div id="bmsGrid" class="bms-grid" style="display: none;">
        <div class="bms-card good clickable" onclick="showCellVoltages()"><div class="label">总压</div><div class="value" id="bmsTotalV">--</div><div class="unit">V</div></div>
        <div class="bms-card highlight clickable" onclick="showCellVoltages()"><div class="label">最高</div><div class="value" id="bmsCellMax">--</div><div class="unit">V</div></div>
        <div class="bms-card clickable" onclick="showCellVoltages()"><div class="label">最低</div><div class="value" id="bmsCellMin">--</div><div class="unit">V</div></div>
        <div class="bms-card clickable" onclick="showCellVoltages()"><div class="label">平均</div><div class="value" id="bmsCellAvg">--</div><div class="unit">V</div></div>
        <div class="bms-card warn clickable" onclick="showCellVoltages()"><div class="label">压差</div><div class="value" id="bmsCellDelta">--</div><div class="unit">V</div></div>
        <div class="bms-card"><div class="label">总电量</div><div class="value" id="bmsCapNominal">--</div><div class="unit">Ah</div></div>
        <div class="bms-card highlight"><div class="label">剩余电量</div><div class="value" id="bmsSoc">--</div><div class="unit">%</div></div>
        <div class="bms-card"><div class="label">温1</div><div class="value" id="bmsTemp1">--</div><div class="unit">°C</div></div>
        <div class="bms-card"><div class="label">温2</div><div class="value" id="bmsTemp2">--</div><div class="unit">°C</div></div>
        <div class="bms-card warn"><div class="label">MOS温度</div><div class="value" id="bmsMosTemp">--</div><div class="unit">°C</div></div>
      </div>
      <div id="bmsPwdRow" class="bms-pwd-row" style="display: none; margin-top: 8px;">
        <div class="bms-card"><div class="label">设备密码</div><div class="value" id="bmsDevicePwd" style="font-size: 0.85rem;">--</div></div>
        <div class="bms-card"><div class="label">设置密码</div><div class="value" id="bmsSetupPwd" style="font-size: 0.85rem;">--</div></div>
      </div>
      <div id="bmsNoData" style="font-size: 0.82rem; color: #64748b; text-align: center; padding: 16px;">连接BMS后显示电池数据</div>
    </div>

    <div class="divider"></div>

    <div>
      <div style="font-size: 0.9rem; font-weight: 600; margin-bottom: 10px; color: #7dd3fc;">BMS 开关控制</div>
      <div class="relay-row" style="margin-bottom: 8px; flex-wrap: wrap; gap: 20px;">
        <label class="switch-item">
          <span class="switch"><input type="checkbox" id="swCharge" onchange="toggleBmsSwitch('charge', this.checked)"><span class="slider"></span></span>充电
        </label>
        <label class="switch-item">
          <span class="switch"><input type="checkbox" id="swDischarge" onchange="toggleBmsSwitch('discharge', this.checked)"><span class="slider"></span></span>放电
        </label>
        <label class="switch-item">
          <span class="switch"><input type="checkbox" id="swBalance" onchange="toggleBmsSwitch('balance', this.checked)"><span class="slider"></span></span>均衡
        </label>
        <span id="swTip" style="font-size: 0.78rem; color: #64748b; align-self: center;">需先连接BMS</span>
      </div>
      <div style="margin-top: 12px; padding-top: 10px; border-top: 1px solid #2d3148;">
        <div style="font-size: 0.8rem; color: #94a3b8; margin-bottom: 8px;">自动均衡控制（独立运行，手动操作均衡开关会关闭）</div>
        <div class="relay-row" style="flex-wrap: wrap; gap: 12px; align-items: center;">
          <label class="switch-item" style="font-size: 0.8rem;">
            <span class="switch"><input type="checkbox" id="autoBalCharge" onchange="toggleAutoBalance('charge', this.checked)"><span class="slider"></span></span>充电均衡
          </label>
          <input type="number" id="autoBalChargeVolt" step="0.01" min="2.0" max="5.0" value="3.40" style="width:60px;background:#0f1117;border:1px solid #3b4268;border-radius:4px;color:#e2e8f0;padding:2px 4px;font-size:0.8rem;" onchange="saveAutoBalanceVolt('charge')"><span style="font-size:0.75rem;color:#64748b;">V</span>
        </div>
        <div class="relay-row" style="flex-wrap: wrap; gap: 12px; align-items: center; margin-top: 6px;">
          <label class="switch-item" style="font-size: 0.8rem;">
            <span class="switch"><input type="checkbox" id="autoBalStatic" onchange="toggleAutoBalance('static', this.checked)"><span class="slider"></span></span>静态均衡
          </label>
          <input type="number" id="autoBalStaticVolt" step="0.01" min="2.0" max="5.0" value="3.00" style="width:60px;background:#0f1117;border:1px solid #3b4268;border-radius:4px;color:#e2e8f0;padding:2px 4px;font-size:0.8rem;" onchange="saveAutoBalanceVolt('static')"><span style="font-size:0.75rem;color:#64748b;">V</span>
        </div>
      </div>
    </div>

    <div class="divider"></div>

    <div>
      <div style="font-size: 0.9rem; font-weight: 600; margin-bottom: 10px; color: #7dd3fc;">BLE 中继</div>
      <div class="relay-row">
        <label style="font-size: 0.85rem; color: #94a3b8; white-space: nowrap;">中继名称：</label>
        <input id="relayNameInput" class="relay-name-input" type="text" placeholder="JK-BMS-Relay" maxlength="20" spellcheck="false">
        <button class="btn btn-relay-save" onclick="saveRelayName()">保存名称</button>
      </div>
      <div class="relay-row" style="margin-top: 10px; margin-bottom: 10px; flex-wrap: wrap; gap: 8px;">
        <button class="btn btn-relay-on" onclick="relayOn2min()">启动2分钟</button>
        <button class="btn btn-relay-on" onclick="relayOnPermanent()" style="background: #7c3aed;">永久启动</button>
        <button class="btn btn-relay-off" onclick="relayOff()">关闭中继</button>
        <div class="relay-status">
          <span>状态:</span><b id="relayState">未开启</b>
          <span style="margin-left: 5px;">手机:</span><b id="relayPhone">未连接</b>
          <span id="relayRssiInfo" style="margin-left: 5px;font-size:0.78rem;color:#64748b;display:none;"></span>
          <span id="relayCountdown" style="margin-left: 10px; display: none;">剩余 <b id="relayCountdownVal">0</b> 秒自动关闭</span>
        </div>
      </div>

      <div class="divider"></div>

      <div style="font-size: 0.9rem; font-weight: 600; margin-bottom: 10px; color: #7dd3fc;">白名单管理</div>
      <div class="relay-row" style="margin-bottom: 8px;">
        <label style="font-size: 0.85rem; color: #94a3b8; white-space: nowrap;">
          <input type="checkbox" id="wlEnabled" onchange="toggleWhitelist()" style="margin-right: 6px;">启用白名单
        </label>
        <label style="font-size: 0.85rem; color: #94a3b8; white-space: nowrap; margin-left: 16px;">
          <input type="checkbox" id="wlAutoLearn" onchange="toggleAutoLearn()" style="margin-right: 6px;">自动学习
        </label>
      </div>
      <div class="relay-row" style="margin-bottom: 8px;">
        <input id="wlMacInput" class="relay-name-input" type="text" placeholder="MAC: xx:xx:xx:xx:xx:xx" spellcheck="false"
               oninput="formatMacInput(this)" style="flex: 1; min-width: 180px;">
        <button class="btn btn-relay-save" onclick="addWhitelist()">添加</button>
        <button id="wlAddCurrentBtn" class="btn btn-relay-on" onclick="addCurrentPhone()">添加当前手机</button>
      </div>
      <div style="font-size: 0.8rem; color: #64748b; margin-bottom: 4px;">白名单设备：</div>
      <div id="wlList" style="font-family: monospace; font-size: 0.8rem; color: #94a3b8; max-height: 120px; overflow-y: auto;">
        <div style="opacity: 0.5;">暂无白名单设备</div>
      </div>

      <div class="divider"></div>

      <div style="font-size: 0.9rem; font-weight: 600; margin-bottom: 10px; color: #7dd3fc;">AP 热点设置</div>
      <div class="relay-row" style="margin-bottom: 8px;">
        <label style="font-size: 0.85rem; color: #94a3b8; white-space: nowrap;">热点名称</label>
        <input id="apSsidInput" class="relay-name-input" type="text" maxlength="32" style="flex: 1; min-width: 160px;">
      </div>
      <div class="relay-row" style="margin-bottom: 8px;">
        <label style="font-size: 0.85rem; color: #94a3b8; white-space: nowrap;">新密码</label>
        <input id="apPwdInput" class="relay-name-input" type="text" placeholder="8-63位，留空则不变" style="flex: 1; min-width: 160px;">
      </div>
      <div class="relay-row">
        <button class="btn btn-relay-save" onclick="saveApConfig()">保存设置</button>
      </div>
    </div>
  </div>
</div>

<script>
  // ── 状态徽章 ──
  const stateMap = {
    idle:         { cls: 'badge-idle',         text: '空闲' },
    scanning:     { cls: 'badge-scanning',      text: '扫描中…' },
    connecting:   { cls: 'badge-connecting',    text: '连接中…' },
    connected:    { cls: 'badge-connected',     text: '已连接' },
    disconnected: { cls: 'badge-disconnected',  text: '已断开' },
  };

  function updateBadge(state, mac) {
    const info = stateMap[state] || stateMap.idle;
    const el = document.getElementById('stateBadge');
    if (el) {
      el.className = 'badge ' + info.cls;
      el.textContent = info.text;
    }
    const macEl = document.getElementById('stateMac');
    if (macEl) macEl.textContent = mac || '';
  }

  // ── RSSI 信号强度显示 ──
  function rssiColor(rssi) {
    if (rssi >= -50) return '#4ade80';  // 优秀：绿色
    if (rssi >= -70) return '#facc15';  // 良好：黄色
    if (rssi >= -85) return '#fb923c';  // 一般：橙色
    return '#f87171';                   // 差：红色
  }
  function rssiLabel(rssi) {
    if (rssi >= -50) return '优';
    if (rssi >= -70) return '良';
    if (rssi >= -85) return '一般';
    return '差';
  }

  // ── MAC 地址实时格式化（自动补全冒号）──
  function formatMacInput(el) {
    let v = el.value.replace(/[^0-9a-fA-F]/g, '').toLowerCase().substring(0, 12);
    let out = '';
    for (let i = 0; i < v.length; i++) {
      if (i > 0 && i % 2 === 0) out += ':';
      out += v[i];
    }
    el.value = out;
  }

  // ── 连接 / 断开 ──
  async function doConnect() {
    let mac = document.getElementById('macInput').value.trim().toLowerCase().replace(/-/g, '');
    if (mac && !mac.includes(':')) {
      mac = mac.replace(/([0-9a-f]{2})(?=[0-9a-f])/g, '$1:');
    }
    if (!/^([0-9a-f]{2}:){5}[0-9a-f]{2}$/.test(mac)) {
      alert('MAC 格式不正确，应为 xx:xx:xx:xx:xx:xx');
      return;
    }
    await fetch('/connect', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ mac })
    });
  }

  async function doDisconnect() {
    await fetch('/disconnect', { method: 'POST' });
  }

  // ── BMS 开关控制（充电/放电/均衡）──
  async function toggleBmsSwitch(type, enabled) {
    const idMap = { charge: 'swCharge', discharge: 'swDischarge', balance: 'swBalance' };
    const elId = idMap[type];
    try {
      const res = await fetch('/bms/switch', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ type: type, enabled: enabled })
      });
      if (!res.ok) {
        const msg = await res.text();
        alert('设置失败：' + msg);
        if (elId) document.getElementById(elId).checked = !enabled;
      } else if (type === 'balance' && enabled) {
        // 手动开启均衡时，关闭两个自动均衡开关
        document.getElementById('autoBalCharge').checked = false;
        document.getElementById('autoBalStatic').checked = false;
      }
    } catch(e) {
      console.warn('Switch control error:', e);
      alert('网络错误，设置失败');
      if (elId) document.getElementById(elId).checked = !enabled;
    }
  }

  // ── 自动均衡开关控制 ──
  async function toggleAutoBalance(mode, enabled) {
    try {
      const res = await fetch('/bms/auto_balance', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ mode: mode, enabled: enabled })
      });
      if (!res.ok) {
        const msg = await res.text();
        alert('设置失败：' + msg);
        const elId = mode === 'charge' ? 'autoBalCharge' : 'autoBalStatic';
        document.getElementById(elId).checked = !enabled;
      }
    } catch(e) {
      console.warn('Auto balance control error:', e);
      alert('网络错误，设置失败');
    }
  }

  async function saveAutoBalanceVolt(mode) {
    const voltId = mode === 'charge' ? 'autoBalChargeVolt' : 'autoBalStaticVolt';
    const volt = parseFloat(document.getElementById(voltId).value) || (mode === 'charge' ? 3.4 : 3.0);
    try {
      await fetch('/bms/auto_balance/volt', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ mode: mode, volt: volt })
      });
    } catch(e) {
      console.warn('Save volt error:', e);
    }
  }

  // 更新开关可用状态（根据BMS连接情况）
  function updateSwitchAvailability(connected) {
    const ids = ['swCharge', 'swDischarge', 'swBalance'];
    const tip = document.getElementById('swTip');
    ids.forEach(id => {
      const el = document.getElementById(id);
      if (el) el.disabled = !connected;
    });
    if (tip) {
      if (!connected) {
        tip.textContent = '需先连接BMS';
        tip.style.display = 'inline';
      } else {
        tip.style.display = 'none';
      }
    }
  }

  // 更新开关选中状态（从BMS读取的实际状态）
  function updateSwitchStates(st) {
    if (!st.sw_valid) return;
    const mapping = [
      { id: 'swCharge', val: 'sw_charge' },
      { id: 'swDischarge', val: 'sw_discharge' },
      { id: 'swBalance', val: 'sw_balance' }
    ];
    mapping.forEach(item => {
      const el = document.getElementById(item.id);
      if (el && document.activeElement !== el) {
        el.checked = !!st[item.val];
      }
    });
    // 更新自动均衡开关和阈值
    const autoBalChargeEl = document.getElementById('autoBalCharge');
    const autoBalStaticEl = document.getElementById('autoBalStatic');
    const autoBalChargeVoltEl = document.getElementById('autoBalChargeVolt');
    const autoBalStaticVoltEl = document.getElementById('autoBalStaticVolt');
    if (autoBalChargeEl && document.activeElement !== autoBalChargeEl) {
      autoBalChargeEl.checked = !!st.auto_bal_charge;
    }
    if (autoBalStaticEl && document.activeElement !== autoBalStaticEl) {
      autoBalStaticEl.checked = !!st.auto_bal_static;
    }
    if (autoBalChargeVoltEl && document.activeElement !== autoBalChargeVoltEl) {
      autoBalChargeVoltEl.value = (st.auto_bal_charge_volt || 3.4).toFixed(2);
    }
    if (autoBalStaticVoltEl && document.activeElement !== autoBalStaticVoltEl) {
      autoBalStaticVoltEl.value = (st.auto_bal_static_volt || 3.0).toFixed(2);
    }
  }

  // 点击"电池信息"标题切换密码显示
  let bmsPwdShown = false;
  async function toggleBmsPwd() {
    bmsPwdShown = !bmsPwdShown;
    const pwdRow = document.getElementById('bmsPwdRow');
    const toggle = document.getElementById('bmsPwdToggle');
    pwdRow.style.display = bmsPwdShown ? 'grid' : 'none';
    toggle.textContent = bmsPwdShown ? '▾' : '▸';
    if (bmsPwdShown) {
      try {
        await fetch('/bms/request/deviceinfo', { method: 'POST' });
        setTimeout(poll, 500);
      } catch(e) {}
    }
  }

  // 更新BMS电池数据显示
  function updateBmsData(st) {
    const grid = document.getElementById('bmsGrid');
    const pwdRow = document.getElementById('bmsPwdRow');
    const noData = document.getElementById('bmsNoData');
    if (!st.bms_valid) {
      grid.style.display = 'none';
      pwdRow.style.display = 'none';
      noData.style.display = 'block';
      gCellVoltages = [];
      gCellCount = 0;
      return;
    }
    grid.style.display = 'grid';
    noData.style.display = 'none';
    document.getElementById('bmsTotalV').textContent = st.total_v.toFixed(2);
    document.getElementById('bmsCellMax').textContent = st.cell_max.toFixed(3);
    document.getElementById('bmsCellMin').textContent = st.cell_min.toFixed(3);
    document.getElementById('bmsCellAvg').textContent = st.cell_avg.toFixed(3);
    document.getElementById('bmsCellDelta').textContent = st.cell_delta.toFixed(3);
    document.getElementById('bmsCapNominal').textContent = st.cap_nominal.toFixed(1);
    document.getElementById('bmsSoc').textContent = st.soc;
    document.getElementById('bmsTemp1').textContent = st.temp1.toFixed(1);
    document.getElementById('bmsTemp2').textContent = st.temp2.toFixed(1);
    document.getElementById('bmsMosTemp').textContent = st.mos_temp.toFixed(1);
    document.getElementById('bmsDevicePwd').textContent = st.device_pwd || '--';
    document.getElementById('bmsSetupPwd').textContent = st.setup_pwd || '--';
    pwdRow.style.display = bmsPwdShown ? 'grid' : 'none';
    // 保存单体电压数据
    gCellVoltages = st.cell_voltages || [];
    gCellCount = st.cell_count || 0;
    gCellMax = st.cell_max || 0;
    gCellMin = (typeof st.cell_min === 'number') ? st.cell_min : 99;
    gTotalV = st.total_v || 0;
    gCellDelta = st.cell_delta || 0;
    // 弹窗打开时立即刷新
    const modal = document.getElementById('cellModal');
    if (modal && modal.style.display === 'flex') {
      renderCellVoltages();
    }
  }

  async function poll() {
    try {
      const st = await fetch('/status').then(r => r.json());
      updateBadge(st.state, st.mac);
      if (st.mac) {
        // MAC输入框只在未聚焦且为空时才更新（避免覆盖用户输入）
        const mi = document.getElementById('macInput');
        if (mi && !mi.matches(':focus') && !mi.value) mi.value = st.mac;
      }
      // 根据BMS连接状态启用/禁用开关
      updateSwitchAvailability(st.connected);
      // 更新开关实际状态
      if (st.connected) updateSwitchStates(st);
      // 更新BMS电池数据
      updateBmsData(st);
      // 更新BMS RSSI信号
      const rssiEl = document.getElementById('bmsRssiInfo');
      if (rssiEl) {
        if (st.connected && st.bms_rssi && st.bms_rssi < 0) {
          rssiEl.style.color = rssiColor(st.bms_rssi);
          rssiEl.textContent = 'BMS信号: ' + st.bms_rssi + 'dBm (' + rssiLabel(st.bms_rssi) + ')';
        } else {
          rssiEl.style.color = '#64748b';
          rssiEl.textContent = 'BMS信号: 待连接';
        }
      }
    } catch(e) { console.warn('Poll error:', e); }
  }
  // ── 中继控制 ──
  async function saveRelayName() {
    const name = document.getElementById('relayNameInput').value.trim();
    if (!name) {
      alert('名称不能为空');
      return;
    }
    await fetch('/relay/name', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ name })
    });
    alert('名称已保存，中继将重启');
  }

  async function relayOn2min() {
    await fetch('/relay/on', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ permanent: false })
    });
  }

  async function relayOnPermanent() {
    await fetch('/relay/on', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ permanent: true })
    });
  }

  async function relayOff() {
    await fetch('/relay/off', { method: 'POST' });
  }

  // ── 白名单控制 ──
  async function toggleWhitelist() {
    const enabled = document.getElementById('wlEnabled').checked;
    await fetch('/relay/whitelist/enable', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ enabled })
    });
  }

  async function toggleAutoLearn() {
    const enabled = document.getElementById('wlAutoLearn').checked;
    await fetch('/relay/whitelist/autolearn', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ enabled })
    });
    pollRelay();
  }

  async function addWhitelist() {
    let mac = document.getElementById('wlMacInput').value.trim().toLowerCase().replace(/-/g, '');
    // 自动补全冒号
    if (mac && !mac.includes(':')) {
      mac = mac.replace(/([0-9a-f]{2})(?=[0-9a-f])/g, '$1:');
    }
    if (!/^([0-9a-f]{2}:){5}[0-9a-f]{2}$/.test(mac)) {
      alert('MAC 格式不正确，应为 xx:xx:xx:xx:xx:xx');
      return;
    }
    await fetch('/relay/whitelist/add', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ mac })
    });
    document.getElementById('wlMacInput').value = '';
    pollRelay();
  }

  async function removeWhitelist(mac) {
    if (!confirm('确定要从白名单中删除 ' + mac + ' 吗？')) return;
    await fetch('/relay/whitelist/remove', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ mac })
    });
    pollRelay();
  }

  async function addCurrentPhone() {
    const res = await fetch('/relay/whitelist/addcurrent', { method: 'POST' });
    if (res.ok) {
      alert('已将当前连接的手机添加到白名单');
      pollRelay();
    } else {
      const msg = await res.text();
      alert('添加失败：' + msg + '\n\n请先用蓝牙App连接中继，再点击此按钮');
    }
  }

  // ── AP 配置保存（主页面修改SSID/密码） ──
  async function saveApConfig() {
    const ssid = document.getElementById('apSsidInput').value.trim();
    const pwd = document.getElementById('apPwdInput').value;
    if (ssid.length < 1 || ssid.length > 32) {
      alert('热点名称长度需为1-32个字符');
      return;
    }
    if (pwd && (pwd.length < 8 || pwd.length > 63)) {
      alert('密码长度必须是8-63位');
      return;
    }
    const body = { ssid };
    if (pwd) body.password = pwd;
    const res = await fetch('/ap/config', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(body)
    });
    if (res.ok) {
      alert('设置已保存！\n\n热点将重启，请用新密码重新连接');
      document.getElementById('apPwdInput').value = '';
    } else {
      alert('保存失败');
    }
  }

  async function loadApStatus() {
    try {
      const st = await fetch('/ap/status').then(r => r.json());
      const ssidInput = document.getElementById('apSsidInput');
      if (ssidInput) ssidInput.value = st.ssid;
      if (new URLSearchParams(window.location.search).get('saved') === '1') {
        const tip = document.getElementById('mainSuccessTip');
        if (tip) tip.style.display = 'block';
        setTimeout(() => { if (tip) tip.style.display = 'none'; }, 4000);
      }
    } catch(e) { console.warn('AP status error:', e); }
  }

  function updateRelayStatus(st) {
    document.getElementById('relayState').textContent = st.running ? '运行中' : '未开启';
    document.getElementById('relayState').style.color = st.running ? '#4ade80' : '#64748b';
    document.getElementById('relayPhone').textContent = st.phone_connected ? '已连接' : '未连接';
    document.getElementById('relayPhone').style.color = st.phone_connected ? '#4ade80' : '#64748b';
    // 中继RSSI信号
    const rrEl = document.getElementById('relayRssiInfo');
    if (rrEl) {
      if (st.phone_connected && st.relay_rssi && st.relay_rssi < 0) {
        rrEl.style.display = 'inline';
        rrEl.style.color = rssiColor(st.relay_rssi);
        rrEl.textContent = '信号: ' + st.relay_rssi + 'dBm (' + rssiLabel(st.relay_rssi) + ')';
      } else {
        rrEl.style.display = 'none';
      }
    }
    // 倒计时（只有非永久模式才显示）
    if (st.running && !st.phone_connected && !st.permanent && st.remaining > 0) {
      document.getElementById('relayCountdown').style.display = 'inline';
      document.getElementById('relayCountdownVal').textContent = st.remaining;
    } else {
      document.getElementById('relayCountdown').style.display = 'none';
    }
    // 白名单状态（只在checkbox未被focus时更新，避免影响用户点击）
    const wlEnabledEl = document.getElementById('wlEnabled');
    if (document.activeElement !== wlEnabledEl) {
      wlEnabledEl.checked = st.whitelist_enabled;
    }
    // 自动学习状态（只在checkbox未被focus时更新）
    const wlAutoLearnEl = document.getElementById('wlAutoLearn');
    if (document.activeElement !== wlAutoLearnEl) {
      wlAutoLearnEl.checked = st.whitelist_auto_learn;
    }
    // 更新白名单列表
    const wlList = document.getElementById('wlList');
    if (!st.whitelist || st.whitelist.length === 0) {
      wlList.innerHTML = '<div style="opacity: 0.5;">暂无白名单设备</div>';
    } else {
      let html = '';
      st.whitelist.forEach(mac => {
        html += '<div style="display: flex; align-items: center; justify-content: space-between; padding: 3px 0;">'
              + '<span>' + mac + '</span>'
              + '<button onclick="removeWhitelist(\'' + mac + '\')" style="background:#475569;color:#fff;border:none;border-radius:4px;padding:2px 8px;cursor:pointer;font-size:0.75rem;">删除</button>'
              + '</div>';
      });
      wlList.innerHTML = html;
    }
  }

  // 初始化时获取中继名称和AP状态（只执行一次）
  (async () => {
    try {
      const st = await fetch('/relay/status').then(r => r.json());
      if (st.name) document.getElementById('relayNameInput').value = st.name;
      updateRelayStatus(st);
    } catch(e) { console.warn('Relay init error:', e); }
    try {
      await loadApStatus();
    } catch(e) {}
  })();

  async function pollRelay() {
    try {
      const st = await fetch('/relay/status').then(r => r.json());
      updateRelayStatus(st);
    } catch(e) { console.warn('Relay poll error:', e); }
  }

  // ── 初始化（读取当前状态）──
  (async () => {
    try {
      await poll();
    } catch(e) {}
  })();

  // 禁止双击缩放（iOS Safari兼容）
  let lastTouchEnd = 0;
  document.addEventListener('touchend', function(e) {
    const now = Date.now();
    if (now - lastTouchEnd <= 300) {
      e.preventDefault();
    }
    lastTouchEnd = now;
  }, { passive: false });

  // 固定轮询状态（名称输入框只在初始化时填充一次）
  setInterval(poll, 1000);
  setInterval(pollRelay, 1000);

  // ── 单体电压弹出层 ──
  let gCellVoltages = [];
  let gCellCount = 0;
  let gCellMax = 0, gCellMin = 99;
  let gTotalV = 0, gCellDelta = 0;
  let cellModalTimer = null;

  function renderCellVoltages() {
    const grid = document.getElementById('cellGrid');
    const titleExtra = document.getElementById('cellTotalVDelta');
    if (!grid) return;
    if (titleExtra) {
      titleExtra.textContent = '(总压' + gTotalV.toFixed(2) + 'V · 最高' + gCellMax.toFixed(3) + 'V · 最低' + gCellMin.toFixed(3) + 'V · 压差' + gCellDelta.toFixed(3) + 'V)';
    }
    grid.innerHTML = '';
    for (let i = 0; i < gCellCount && i < gCellVoltages.length; i++) {
      const v = gCellVoltages[i];
      const isMax = v === gCellMax;
      const isMin = v === gCellMin;
      const item = document.createElement('div');
      item.className = 'cell-item' + (isMax ? ' max' : '') + (isMin ? ' min' : '');
      item.innerHTML = '<div class="num">#' + (i + 1) + '</div><div class="volt">' + v.toFixed(3) + '</div>';
      grid.appendChild(item);
    }
  }

  function showCellVoltages() {
    if (gCellCount === 0 || gCellVoltages.length === 0) {
      alert('暂无单体电压数据');
      return;
    }
    const modal = document.getElementById('cellModal');
    renderCellVoltages();
    modal.style.display = 'flex';
    // 弹窗打开期间每秒自动刷新
    if (cellModalTimer) clearInterval(cellModalTimer);
    cellModalTimer = setInterval(renderCellVoltages, 1000);
  }

  function closeCellModal() {
    document.getElementById('cellModal').style.display = 'none';
    if (cellModalTimer) {
      clearInterval(cellModalTimer);
      cellModalTimer = null;
    }
  }

  // 点击遮罩层关闭
  document.getElementById('cellModal').addEventListener('click', function(e) {
    if (e.target === this) closeCellModal();
  });
</script>

<!-- 单体电压弹出层 -->
<div id="cellModal" class="modal-overlay">
  <div class="modal-content">
    <div class="modal-header" style="margin-bottom:8px;">
      <div class="modal-title">单体电压详情</div>
      <button class="modal-close" onclick="closeCellModal()">关闭</button>
    </div>
    <div id="cellTotalVDelta" style="font-size:0.75rem;color:#94a3b8;font-weight:400;margin-bottom:16px;"></div>
    <div id="cellGrid" class="cell-grid"></div>
  </div>
</div>

</body>
</html>
)===";

void handleRoot() {
  server.send_P(200, "text/html", INDEX_HTML);
}

void handleStatus() {
  StaticJsonDocument<2048> doc;
  doc["state"] = stateStr();
  doc["mac"] = targetMAC.c_str();
  doc["connected"] = connected;
  doc["sw_valid"] = bmsSwitchValid;
  doc["sw_charge"] = bmsChargeOn;
  doc["sw_discharge"] = bmsDischargeOn;
  doc["sw_balance"] = bmsBalanceOn;
  doc["bms_valid"] = bmsDataValid;
  doc["cell_max"] = bmsCellMax;
  doc["cell_min"] = bmsCellMin;
  doc["cell_avg"] = bmsCellAvg;
  doc["cell_delta"] = bmsCellDelta;
  doc["total_v"] = bmsTotalVoltage;
  doc["soc"] = bmsSoc;
  doc["temp1"] = bmsTemp1;
  doc["temp2"] = bmsTemp2;
  doc["mos_temp"] = bmsMosTemp;
  doc["cap_nominal"] = bmsCapNominal;
  doc["device_pwd"] = bmsDevicePwd;
  doc["setup_pwd"] = bmsSetupPwd;
  doc["cell_count"] = bmsCellCount;
  JsonArray arr = doc.createNestedArray("cell_voltages");
  for (uint8_t i = 0; i < bmsCellCount && i < 32; i++) {
    arr.add(bmsCellVoltages[i]);
  }
  doc["auto_bal_charge"] = autoBalanceCharge;
  doc["auto_bal_charge_volt"] = autoBalanceChargeVolt;
  doc["auto_bal_static"] = autoBalanceStatic;
  doc["auto_bal_static_volt"] = autoBalanceStaticVolt;
  doc["bms_rssi"] = bmsRssi;
  doc["relay_rssi"] = relayRssi;

  char out[2048];
  size_t len = serializeJson(doc, out, sizeof(out));
  if (len >= sizeof(out) - 1) {
    server.send(500, "application/json", "{\"error\":\"response too large\"}");
    return;
  }
  server.send(200, "application/json", out);
}

void handleConnect() {
  if (server.method() != HTTP_POST) { server.send(405); return; }
  StaticJsonDocument<128> doc;
  if (deserializeJson(doc, server.arg("plain"))) { server.send(400, "text/plain", "Bad JSON"); return; }

  String mac = doc["mac"] | "";
  mac.toLowerCase(); mac.trim();
  if (mac.length() != 17) { server.send(400, "text/plain", "Invalid MAC"); return; }

  if (connected && advDevice) {
    NimBLEClient* c = NimBLEDevice::getClientByPeerAddress(advDevice->getAddress());
    if (c) c->disconnect();
  }
  targetMAC = mac.c_str();
  doConnect = false;
  connected = false;
  wantConnection = true;
  connState = STATE_SCANNING;
  lastScanTime = 0;

  prefs.begin("jkbms", false);
  prefs.putString("mac", mac);
  prefs.end();

  server.send(200, "text/plain", "OK");
}

void handleDisconnect() {
  if (connected && advDevice) {
    NimBLEClient* c = NimBLEDevice::getClientByPeerAddress(advDevice->getAddress());
    if (c) c->disconnect();
  }

  isManualDisconnect = true;
  disconnectTime = millis();
  wantConnection = false;
  doConnect = false;
  connState = STATE_IDLE;

  Serial.println("Manual disconnect: will auto-reconnect after 10min");
  server.send(200, "text/plain", "OK");
}

void handleRelayStatus() {
  bool isRunning = bmsRelay.is_running();
  bool phoneConnected = bmsRelay.is_phone_connected();
  unsigned long remaining = 0;
  if (isRunning && !phoneConnected && !relayPermanent) {
    remaining = (RELAY_TIMEOUT - (millis() - relayStartTime)) / 1000;
    if (remaining > RELAY_TIMEOUT / 1000) remaining = 0;
  }

  String wlJson = "[";
  const auto& wl = bmsRelay.get_whitelist();
  for (size_t i = 0; i < wl.size(); i++) {
    if (i > 0) wlJson += ",";
    wlJson += "\"" + String(wl[i].c_str()) + "\"";
  }
  wlJson += "]";

  char out[512];
  snprintf(out, sizeof(out),
    "{\"running\":%s,\"phone_connected\":%s,\"remaining\":%lu,\"name\":\"%s\","
    "\"permanent\":%s,\"whitelist_enabled\":%s,\"whitelist_auto_learn\":%s,\"whitelist\":%s,"
    "\"relay_rssi\":%d}",
    isRunning ? "true" : "false",
    phoneConnected ? "true" : "false",
    remaining,
    relayDeviceName.c_str(),
    relayPermanent ? "true" : "false",
    whitelistEnabled ? "true" : "false",
    whitelistAutoLearn ? "true" : "false",
    wlJson.c_str(),
    relayRssi
  );
  server.send(200, "application/json", out);
}

void handleRelayOn() {
  if (server.method() != HTTP_POST) { server.send(405); return; }
  bool permanent = false;
  if (server.hasArg("plain")) {
    StaticJsonDocument<64> doc;
    if (!deserializeJson(doc, server.arg("plain"))) {
      permanent = doc["permanent"] | false;
    }
  }
  startRelay(permanent);
  server.send(200, "text/plain", "OK");
}

void handleRelayOff() {
  if (server.method() != HTTP_POST) { server.send(405); return; }
  stopRelay();
  server.send(200, "text/plain", "OK");
}

void handleRelayName() {
  if (server.method() == HTTP_GET) {
    char out[64];
    snprintf(out, sizeof(out), "{\"name\":\"%s\"}", relayDeviceName.c_str());
    server.send(200, "application/json", out);
    return;
  }
  if (server.method() != HTTP_POST) { server.send(405); return; }

  StaticJsonDocument<128> doc;
  if (deserializeJson(doc, server.arg("plain"))) { server.send(400, "text/plain", "Bad JSON"); return; }

  String name = doc["name"] | "";
  name.trim();
  if (name.length() == 0 || name.length() > 20) {
    server.send(400, "text/plain", "Invalid name (1-20 chars)");
    return;
  }

  relayDeviceName = name;
  prefs.begin("jkbms", false);
  prefs.putString("relay_name", name);
  prefs.end();

  Serial.printf("[Relay] Name changed to: %s\n", name.c_str());

  bool wasRunning = bmsRelay.is_running();
  bool wasPermanent = relayPermanent;
  if (wasRunning) {
    stopRelay();
    delay(100);
    startRelay(wasPermanent);
  }

  server.send(200, "text/plain", "OK");
}

void handleWhitelistToggle() {
  if (server.method() != HTTP_POST) { server.send(405); return; }
  StaticJsonDocument<64> doc;
  if (deserializeJson(doc, server.arg("plain"))) { server.send(400, "text/plain", "Bad JSON"); return; }
  whitelistEnabled = doc["enabled"] | false;
  bmsRelay.set_whitelist_enabled(whitelistEnabled);
  saveWhitelistToPrefs();
  Serial.printf("[Whitelist] Enabled: %s\n", whitelistEnabled ? "ON" : "OFF");
  server.send(200, "text/plain", "OK");
}

void handleWhitelistAutoLearn() {
  if (server.method() != HTTP_POST) { server.send(405); return; }
  whitelistAutoLearn = true;
  bmsRelay.set_auto_learn(true);
  saveWhitelistToPrefs();
  Serial.println("[Whitelist] Auto-learn: ON (will auto-disable after first device added)");
  server.send(200, "text/plain", "OK");
}

void handleWhitelistAdd() {
  if (server.method() != HTTP_POST) { server.send(405); return; }
  StaticJsonDocument<128> doc;
  if (deserializeJson(doc, server.arg("plain"))) { server.send(400, "text/plain", "Bad JSON"); return; }
  String mac = doc["mac"] | "";
  mac.trim();
  mac.toLowerCase();
  if (mac.length() != 17) { server.send(400, "text/plain", "Invalid MAC"); return; }
  bmsRelay.add_to_whitelist(mac.c_str());
  saveWhitelistToPrefs();
  Serial.printf("[Whitelist] Added: %s\n", mac.c_str());
  server.send(200, "text/plain", "OK");
}

void handleWhitelistRemove() {
  if (server.method() != HTTP_POST) { server.send(405); return; }
  StaticJsonDocument<128> doc;
  if (deserializeJson(doc, server.arg("plain"))) { server.send(400, "text/plain", "Bad JSON"); return; }
  String mac = doc["mac"] | "";
  mac.trim();
  mac.toLowerCase();
  bmsRelay.remove_from_whitelist(mac.c_str());
  saveWhitelistToPrefs();
  Serial.printf("[Whitelist] Removed: %s\n", mac.c_str());
  server.send(200, "text/plain", "OK");
}

void handleWhitelistAddCurrent() {
  if (server.method() != HTTP_POST) { server.send(405); return; }
  if (!bmsRelay.is_phone_connected()) {
    server.send(400, "text/plain", "No phone connected");
    return;
  }
  std::string mac = bmsRelay.get_connected_mac();
  if (mac.empty()) {
    server.send(400, "text/plain", "No connected MAC");
    return;
  }
  bmsRelay.add_to_whitelist(mac);
  saveWhitelistToPrefs();
  Serial.printf("[Whitelist] Added current phone: %s\n", mac.c_str());
  server.send(200, "text/plain", "OK");
}

void handleApStatus() {
  char out[128];
  snprintf(out, sizeof(out),
    "{\"ssid\":\"%s\",\"password_changed\":%s}",
    apSSID.c_str(),
    apPasswordChanged ? "true" : "false"
  );
  server.send(200, "application/json", out);
}

void handleApConfig() {
  if (server.method() != HTTP_POST) { server.send(405); return; }
  StaticJsonDocument<256> doc;
  if (deserializeJson(doc, server.arg("plain"))) { server.send(400, "text/plain", "Bad JSON"); return; }

  String newPassword = doc["password"] | "";
  String newSSID = doc["ssid"] | "";
  newPassword.trim();
  newSSID.trim();

  bool ssidChanged = false;
  if (newSSID.length() > 0 && newSSID != apSSID) {
    if (newSSID.length() > 32) {
      server.send(400, "text/plain", "SSID must be 1-32 chars");
      return;
    }
    apSSID = newSSID;
    ssidChanged = true;
  }

  bool pwChanged = false;
  if (newPassword.length() > 0 && newPassword != apPassword) {
    if (newPassword.length() < 8 || newPassword.length() > 63) {
      server.send(400, "text/plain", "Password must be 8-63 chars");
      return;
    }
    apPassword = newPassword;
    apPasswordChanged = true;
    pwChanged = true;
  }

  if (!ssidChanged && !pwChanged) {
    server.send(200, "text/plain", "No change");
    return;
  }

  saveApConfigToPrefs();
  Serial.printf("[AP Config] Config changed (ssid=%d, pw=%d), restarting AP...\n",
                ssidChanged, pwChanged);

  WiFi.softAPdisconnect(true);
  delay(100);
  WiFi.softAP(apSSID.c_str(), apPassword.c_str());
  WiFi.setTxPower(WIFI_POWER_8_5dBm);

  esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
  wifi_config_t wifi_cfg;
  esp_wifi_get_config(WIFI_IF_AP, &wifi_cfg);
  wifi_cfg.ap.beacon_interval = 1000;
  esp_wifi_set_config(WIFI_IF_AP, &wifi_cfg);

  Serial.printf("[AP Config] AP running: %s\n", apSSID.c_str());
  server.send(200, "text/plain", "OK");
}

void handleCaptivePortal() {
  server.sendHeader("Location", String("http://") + WiFi.softAPIP().toString(), true);
  server.send(302, "text/plain", "");
}

// ── BMS 开关控制（充电/放电/均衡）──
// 寄存器地址（参考 jk_bms_ble/switch/__init__.py JK02_24S）:
//   充电=0x1D, 放电=0x1E, 均衡=0x1F
void handleBmsSwitch() {
  if (server.method() != HTTP_POST) { server.send(405); return; }
  StaticJsonDocument<128> doc;
  if (deserializeJson(doc, server.arg("plain"))) { server.send(400, "text/plain", "Bad JSON"); return; }

  String type = doc["type"] | "";
  bool enabled = doc["enabled"] | false;

  uint8_t address = 0;
  if (type == "charge")         address = 0x1D;
  else if (type == "discharge") address = 0x1E;
  else if (type == "balance")   address = 0x1F;
  else { server.send(400, "text/plain", "Invalid switch type"); return; }

  if (!connected) { server.send(400, "text/plain", "BMS not connected"); return; }

  // 写入4字节长度（小端），JK BMS 寄存器通常为 4 字节数据
  writeRegister(address, enabled ? 1 : 0, 4);

  // 乐观更新本地状态，UI立即响应
  if (type == "charge")         bmsChargeOn = enabled;
  else if (type == "discharge") bmsDischargeOn = enabled;
  else if (type == "balance")   bmsBalanceOn = enabled;
  bmsSwitchValid = true;

  // 手动操作均衡开关时，关闭两个自动均衡开关
  if (type == "balance") {
    autoBalanceCharge = false;
    autoBalanceStatic = false;
    saveAutoBalanceToPrefs();
    forceAutoBalanceCheck = true;
    Serial.println("[AutoBalance] Disabled by manual balance switch operation");
  }

  // 主动请求BMS回传最新数据，确认写入生效
  delay(200);                        // 等待BMS处理写入
  writeRegister(0x97, 0, 0);        // 请求0x01设置帧（含开关设置状态）
  delay(200);
  writeRegister(0x96, 0, 0);        // 请求0x02数据帧（含MOS管实时状态）

  Serial.printf("[BMS] Switch '%s' set to %s (reg=0x%02X, len=4)\n", type.c_str(), enabled ? "ON" : "OFF", address);
  server.send(200, "text/plain", "OK");
}

void handleAutoBalance() {
  if (server.method() != HTTP_POST) { server.send(405); return; }
  StaticJsonDocument<128> doc;
  if (deserializeJson(doc, server.arg("plain"))) { server.send(400, "text/plain", "Bad JSON"); return; }

  String mode = doc["mode"] | "";
  bool enabled = doc["enabled"] | false;

  if (mode == "charge") {
    autoBalanceCharge = enabled;
  } else if (mode == "static") {
    autoBalanceStatic = enabled;
  } else {
    server.send(400, "text/plain", "Invalid mode");
    return;
  }

  saveAutoBalanceToPrefs();
  forceAutoBalanceCheck = true;
  Serial.printf("[AutoBalance] %s auto-balance %s\n", mode.c_str(), enabled ? "ON" : "OFF");
  server.send(200, "text/plain", "OK");
}

void handleAutoBalanceVolt() {
  if (server.method() != HTTP_POST) { server.send(405); return; }
  StaticJsonDocument<128> doc;
  if (deserializeJson(doc, server.arg("plain"))) { server.send(400, "text/plain", "Bad JSON"); return; }

  String mode = doc["mode"] | "";
  float volt = doc["volt"] | 0.0f;

  if (volt < 2.0f || volt > 5.0f) {
    server.send(400, "text/plain", "Voltage out of range (2.0-5.0V)");
    return;
  }

  if (mode == "charge") {
    autoBalanceChargeVolt = volt;
  } else if (mode == "static") {
    autoBalanceStaticVolt = volt;
  } else {
    server.send(400, "text/plain", "Invalid mode");
    return;
  }

  saveAutoBalanceToPrefs();
  forceAutoBalanceCheck = true;
  Serial.printf("[AutoBalance] %s threshold set to %.2fV\n", mode.c_str(), volt);
  server.send(200, "text/plain", "OK");
}

void handleBmsRequestDeviceInfo() {
  if (!connected) { server.send(400, "text/plain", "BMS not connected"); return; }
  requestDeviceInfo();
  server.send(200, "text/plain", "OK");
}

void setupWebServer() {
  server.on("/",           HTTP_GET,  handleRoot);
  server.on("/status",     HTTP_GET,  handleStatus);
  server.on("/connect",    HTTP_POST, handleConnect);
  server.on("/disconnect", HTTP_POST, handleDisconnect);
  server.on("/relay/status", HTTP_ANY, handleRelayStatus);
  server.on("/relay/name",   HTTP_ANY, handleRelayName);
  server.on("/relay/on",     HTTP_POST, handleRelayOn);
  server.on("/relay/off",    HTTP_POST, handleRelayOff);
  server.on("/relay/whitelist/enable",    HTTP_POST, handleWhitelistToggle);
  server.on("/relay/whitelist/autolearn", HTTP_POST, handleWhitelistAutoLearn);
  server.on("/relay/whitelist/add",       HTTP_POST, handleWhitelistAdd);
  server.on("/relay/whitelist/remove",    HTTP_POST, handleWhitelistRemove);
  server.on("/relay/whitelist/addcurrent",HTTP_POST, handleWhitelistAddCurrent);
  server.on("/ap/status",   HTTP_GET,  handleApStatus);
  server.on("/ap/config",   HTTP_POST, handleApConfig);
  server.on("/bms/switch",  HTTP_POST, handleBmsSwitch);
  server.on("/bms/request/deviceinfo", HTTP_POST, handleBmsRequestDeviceInfo);
  server.on("/bms/auto_balance", HTTP_POST, handleAutoBalance);
  server.on("/bms/auto_balance/volt", HTTP_POST, handleAutoBalanceVolt);
  server.onNotFound(handleCaptivePortal);
  server.begin();
}
