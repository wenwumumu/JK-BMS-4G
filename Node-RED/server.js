const express = require('express');
const http = require('http');
const WebSocket = require('ws');
const mqtt = require('mqtt');
const sqlite3 = require('sqlite3').verbose();
const { parseTextMessage } = require('./bms-parser');

const config = {
    port: parseInt(process.env.PORT) || 1880,
    mqtt: {
        host: process.env.MQTT_HOST || '127.0.0.1',
        port: parseInt(process.env.MQTT_PORT) || 1883,
        username: process.env.MQTT_USERNAME,
        password: process.env.MQTT_PASSWORD,
        topic: process.env.MQTT_TOPIC || 'T',
        controlTopic: process.env.MQTT_CONTROL_TOPIC || 'R',
        haDiscoveryPrefix: process.env.HA_DISCOVERY_PREFIX || 'homeassistant'
    },
    db: {
        path: './data/bms.db'
    }
};

const app = express();
const server = http.createServer(app);
const wss = new WebSocket.Server({ server, path: '/ws/bms' });

const db = new sqlite3.Database(config.db.path, (err) => {
    if (err) {
        console.error('SQLite连接失败:', err.message);
        process.exit(1);
    }
    console.log('✅ SQLite数据库连接成功');
    initDB();
    loadAppSettings();
});

function initDB() {
    db.run(`CREATE TABLE IF NOT EXISTS bms_data (
        id INTEGER PRIMARY KEY AUTOINCREMENT,
        ts INTEGER NOT NULL,
        totalVoltage REAL,
        current REAL,
        power REAL,
        soc INTEGER,
        soh INTEGER,
        capRemain REAL,
        capNominal REAL,
        cycleCount INTEGER,
        cycleCap REAL,
        temp1 REAL,
        temp2 REAL,
        mosTemp REAL,
        cellCount INTEGER,
        cellVoltages TEXT,
        cellResist TEXT,
        chargeMOS INTEGER,
        dischargeMOS INTEGER,
        balancerOn INTEGER,
        balanceCurr REAL,
        runtimeSec INTEGER,
        errors INTEGER
    )`);

    db.run(`CREATE TABLE IF NOT EXISTS gps_data (
        id INTEGER PRIMARY KEY AUTOINCREMENT,
        ts INTEGER NOT NULL,
        type TEXT NOT NULL,
        lon REAL,
        lat REAL,
        speed REAL,
        fix INTEGER
    )`);

    db.run(`CREATE TABLE IF NOT EXISTS charge_cycles (
        id INTEGER PRIMARY KEY AUTOINCREMENT,
        startTime INTEGER NOT NULL,
        endTime INTEGER,
        startSOC INTEGER,
        endSOC INTEGER,
        startCap REAL,
        endCap REAL,
        totalCharge REAL,
        totalDischarge REAL,
        status TEXT DEFAULT 'active'
    )`);

    db.run(`CREATE TABLE IF NOT EXISTS alarms (
        id INTEGER PRIMARY KEY AUTOINCREMENT,
        ts INTEGER NOT NULL,
        level TEXT NOT NULL,
        message TEXT NOT NULL
    )`);

    db.run(`CREATE TABLE IF NOT EXISTS app_settings (
        key TEXT PRIMARY KEY,
        value TEXT
    )`);

    db.run(`CREATE TABLE IF NOT EXISTS range_learning (
        id INTEGER PRIMARY KEY AUTOINCREMENT,
        ts INTEGER NOT NULL,
        startTs INTEGER,
        endTs INTEGER,
        distance REAL,
        capUsed REAL,
        learnedFactor REAL,
        oldFactor REAL,
        newFactor REAL
    )`);

    // 索引：加速时间范围查询
    db.run(`CREATE INDEX IF NOT EXISTS idx_bms_data_ts ON bms_data(ts)`);
    db.run(`CREATE INDEX IF NOT EXISTS idx_gps_data_ts ON gps_data(ts)`);
    db.run(`CREATE INDEX IF NOT EXISTS idx_alarms_ts ON alarms(ts)`);
    db.run(`CREATE INDEX IF NOT EXISTS idx_charge_cycles_start ON charge_cycles(startTime)`);

    console.log('✅ 数据库表初始化完成');
}

let currentBMSData = null;
let currentRelayState = { enabled: false };
let currentGPSData = null;
let currentSendFreq = { current: 6000, static: 60000 };
let currentAutoBalance = { charge: false, chargeVolt: 3.40, static: false, staticVolt: 3.00 };
let currentChargeCycle = null;
let lastCapRemain = null;
let wsClients = [];
let nominalCapacityFrom01 = null;

// 里程基数与自动学习
let rangeFactor = 2;            // 里程基数 km/Ah，默认2
let learningEnabled = false;    // 自动学习开关
let learningState = {
    phase: 'idle',              // 'idle'(等待满充) | 'tracking'(放电追踪中)
    startTs: null,
    startCap: null,
    startSOC: null,
    lastLearnedFactor: null,    // 最近一次学习到的基数
    lastLearnTs: null
};

// 电池容量校准学习
let capLearningEnabled = false; // 容量校准开关
let calibratedCapacity = null;  // 校准后的总容量(Ah)
let capLearningState = {
    phase: 'idle',              // 'idle'(等待满充) | 'tracking'(放电追踪中)
    startTs: null,
    startCap: null,
    lastLearnedCapacity: null,  // 最近一次学习到的容量
    lastLearnTs: null
};

// 开关验证码
let verifyCode = '1860';        // 默认验证码
let verifyEnabled = false;      // 验证码启用开关

wss.on('connection', (ws) => {
    wsClients.push(ws);
    console.log('🔌 WebSocket客户端已连接, 总数:', wsClients.length);

    if (currentBMSData) {
        ws.send(JSON.stringify(currentBMSData));
    }

    ws.on('close', () => {
        wsClients = wsClients.filter(c => c !== ws);
        console.log('🔌 WebSocket客户端已断开, 总数:', wsClients.length);
    });

    ws.on('error', (err) => {
        console.error('WebSocket错误:', err);
    });
});

function broadcast(data) {
    const json = JSON.stringify(data);
    wsClients.forEach(ws => {
        if (ws.readyState === WebSocket.OPEN) {
            ws.send(json);
        }
    });
}

const mqttOptions = {
    connectTimeout: 10000,
    keepalive: 60
};
if (config.mqtt.username) mqttOptions.username = config.mqtt.username;
if (config.mqtt.password) mqttOptions.password = config.mqtt.password;

const mqttClient = mqtt.connect(`mqtt://${config.mqtt.host}:${config.mqtt.port}`, mqttOptions);

mqttClient.on('connect', () => {
    console.log('✅ MQTT连接成功');
    mqttClient.subscribe(config.mqtt.topic, (err) => {
        if (err) {
            console.error('❌ MQTT订阅失败:', err);
        } else {
            console.log(`✅ 已订阅主题: ${config.mqtt.topic}`);
            publishHADiscovery();
        }
    });
});

mqttClient.on('message', (topic, message) => {
    const payload = message.toString().trim();
    if (!payload) return;

    const parsed = parseTextMessage(payload);
    
    if (parsed.type === 'bms') {
        handleBMSData(parsed.data);
    } else if (parsed.type === 'gps') {
        handleGPSData(parsed.data, 'gps');
    } else if (parsed.type === 'jzdw') {
        handleGPSData(parsed.data, 'jzdw');
    } else if (parsed.type === 'relay') {
        currentRelayState.enabled = parsed.data.enabled;
        if (currentBMSData) {
            currentBMSData.relayEnabled = parsed.data.enabled;
            broadcast(currentBMSData);
        }
    } else if (parsed.type === 'switch') {
        if (currentBMSData) {
            currentBMSData[parsed.data.key] = parsed.data.enabled;
            broadcast(currentBMSData);
        }
    } else if (parsed.type === 'sendfreq') {
        if (parsed.data.current !== undefined) currentSendFreq.current = parsed.data.current;
        if (parsed.data.static !== undefined) currentSendFreq.static = parsed.data.static;
        console.log(`📶 发送频率更新: current=${currentSendFreq.current}ms, static=${currentSendFreq.static}ms`);
    } else if (parsed.type === 'autobal') {
        if (parsed.data.charge !== undefined) currentAutoBalance.charge = parsed.data.charge;
        if (parsed.data.static !== undefined) currentAutoBalance.static = parsed.data.static;
        if (parsed.data.charge_volt !== undefined) currentAutoBalance.chargeVolt = parsed.data.charge_volt;
        if (parsed.data.static_volt !== undefined) currentAutoBalance.staticVolt = parsed.data.static_volt;
        console.log(`⚖️ 自动均衡状态更新: charge=${currentAutoBalance.charge}(${currentAutoBalance.chargeVolt}V), static=${currentAutoBalance.static}(${currentAutoBalance.staticVolt}V)`);
        broadcast({ type: 'autobal', data: currentAutoBalance });
    }
});

mqttClient.on('error', (err) => {
    console.error('❌ MQTT错误:', err);
});

function handleBMSData(data) {
    if (!data) return;

    const now = Date.now();

    if (data.frameType === 0x01) {
        if (data.capNominalValid && data.capNominal !== null) {
            nominalCapacityFrom01 = data.capNominal;
        }
        if (currentBMSData) {
            currentBMSData.chargeMOS = data.chargeMOS;
            currentBMSData.dischargeMOS = data.dischargeMOS;
            currentBMSData.balancerOn = data.balancerOn;
            if (nominalCapacityFrom01 !== null) {
                currentBMSData.capNominal = nominalCapacityFrom01;
            }
            currentBMSData.ts = now;
            broadcast(currentBMSData);
        }
        return;
    }
    
    const maxCellV = data.cellVoltages ? Math.max(...data.cellVoltages) : null;
    const minCellV = data.cellVoltages ? Math.min(...data.cellVoltages.filter(v => v > 0)) : null;
    
    const finalCapNominal = (nominalCapacityFrom01 !== null) ? nominalCapacityFrom01 : data.capNominal;

    // 容量校准：优先使用校准后的容量
    const effectiveCapNominal = calibratedCapacity !== null ? calibratedCapacity : finalCapNominal;
    // SOC 基于剩余容量 / 校准总容量重算
    const effectiveSOC = (effectiveCapNominal && effectiveCapNominal > 0 && data.capRemain != null)
        ? Math.max(0, Math.min(100, Math.round(data.capRemain / effectiveCapNominal * 100)))
        : data.soc;

    const processedData = {
        ...data,
        capNominal: effectiveCapNominal,
        soc: effectiveSOC,
        ts: now,
        power: parseFloat((data.totalVoltage * data.current).toFixed(1)),
        maxCellV: maxCellV,
        minCellV: minCellV,
        avgCellV: data.cellVoltages ? parseFloat((data.cellVoltages.filter(v => v > 0).reduce((a, b) => a + b, 0) / data.cellVoltages.filter(v => v > 0).length).toFixed(3)) : null,
        deltaCellV: maxCellV && minCellV ? parseFloat((maxCellV - minCellV).toFixed(4)) : null
    };

    currentBMSData = processedData;
    currentBMSData.relayEnabled = currentRelayState.enabled;

    db.run(`INSERT INTO bms_data (
        ts, totalVoltage, current, power, soc, soh, capRemain, capNominal,
        cycleCount, cycleCap, temp1, temp2, mosTemp, cellCount,
        cellVoltages, cellResist, chargeMOS, dischargeMOS, balancerOn,
        balanceCurr, runtimeSec, errors
    ) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`, [
        now, processedData.totalVoltage, processedData.current, processedData.power,
        processedData.soc, processedData.soh, processedData.capRemain, processedData.capNominal,
        processedData.cycleCount, processedData.cycleCap, processedData.temp1, processedData.temp2,
        processedData.mosTemp, processedData.cellCount, JSON.stringify(processedData.cellVoltages),
        JSON.stringify(processedData.cellResist), processedData.chargeMOS ? 1 : 0,
        processedData.dischargeMOS ? 1 : 0, processedData.balancerOn ? 1 : 0,
        processedData.balanceCurr, processedData.runtimeSec, processedData.errors
    ]);

    monitorChargeCycle(processedData);
    checkAlarms(processedData);
    publishHAMetrics(processedData);
    updateRangeLearning(processedData);
    updateCapacityLearning(processedData);
    broadcast(processedData);
}

function handleGPSData(data, type) {
    if (!data || !data.lon || !data.lat) return;

    const now = Date.now();
    
    const gpsRecord = {
        ts: now,
        type: type,
        lon: data.lon,
        lat: data.lat,
        speed: data.speed || 0,
        fix: data.fix ? 1 : 0
    };

    currentGPSData = gpsRecord;

    db.run(`INSERT INTO gps_data (ts, type, lon, lat, speed, fix) VALUES (?, ?, ?, ?, ?, ?)`, [
        now, type, data.lon, data.lat, data.speed || 0, data.fix ? 1 : 0
    ]);

    publishHAGPS(gpsRecord);

    // 通过 WebSocket 实时广播 GPS 数据
    broadcast({ type: 'gps', ...gpsRecord });
}

function monitorChargeCycle(data) {
    const current = data.current || 0;
    const isCharging = current < -0.5;
    const isDischarging = current > 0.5;
    const isIdle = !isCharging && !isDischarging;

    if (currentChargeCycle) {
        if (isIdle && currentChargeCycle.status === 'active') {
            currentChargeCycle.endTime = Date.now();
            currentChargeCycle.endSOC = data.soc;
            currentChargeCycle.endCap = data.capRemain;
            currentChargeCycle.status = 'completed';
            
            db.run(`UPDATE charge_cycles SET endTime=?, endSOC=?, endCap=?, status=? WHERE id=?`, [
                currentChargeCycle.endTime, currentChargeCycle.endSOC,
                currentChargeCycle.endCap, currentChargeCycle.status, currentChargeCycle.id
            ]);
            
            console.log(`🔋 充放电周期结束: ID=${currentChargeCycle.id}, SOC: ${currentChargeCycle.startSOC}% -> ${currentChargeCycle.endSOC}%`);
            currentChargeCycle = null;
        } else if (isCharging || isDischarging) {
            if (lastCapRemain !== null && data.capRemain !== null) {
                const capDiff = data.capRemain - lastCapRemain;
                if (isCharging && capDiff > 0) {
                    currentChargeCycle.totalCharge += capDiff;
                } else if (isDischarging && capDiff < 0) {
                    currentChargeCycle.totalDischarge += Math.abs(capDiff);
                }
            }
        }
    } else if (isCharging || isDischarging) {
        currentChargeCycle = {
            startTime: Date.now(),
            startSOC: data.soc,
            startCap: data.capRemain,
            totalCharge: 0,
            totalDischarge: 0,
            status: 'active'
        };

        db.run(`INSERT INTO charge_cycles (startTime, startSOC, startCap, totalCharge, totalDischarge, status) 
                VALUES (?, ?, ?, ?, ?, ?)`, [
            currentChargeCycle.startTime, currentChargeCycle.startSOC,
            currentChargeCycle.startCap, currentChargeCycle.totalCharge,
            currentChargeCycle.totalDischarge, currentChargeCycle.status
        ], function(err) {
            if (!err) currentChargeCycle.id = this.lastID;
        });

        console.log(`🔋 充放电周期开始: ${isCharging ? '充电' : '放电'}, SOC: ${data.soc}%`);
    }

    lastCapRemain = data.capRemain;
}

// ── 里程基数自动学习 ──
function updateRangeLearning(data) {
    if (!learningEnabled) return;

    const current = data.current || 0;
    const isCharging = current < -0.5;
    const soc = data.soc || 0;
    const capRemain = data.capRemain || 0;
    const now = Date.now();

    if (learningState.phase === 'idle') {
        // 等待满充：SOC >= 99% 且正在充电
        if (soc >= 99 && isCharging) {
            learningState.phase = 'tracking';
            learningState.startTs = now;
            learningState.startCap = capRemain;
            learningState.startSOC = soc;
            console.log(`📈 里程学习: 检测到满充, 开始追踪放电周期, SOC=${soc}%, cap=${capRemain}Ah`);
        }
    } else if (learningState.phase === 'tracking') {
        // 追踪中：检测充电再次开始（放电周期结束）
        if (isCharging && learningState.wasDischarging) {
            const capUsed = learningState.startCap - capRemain;
            // 至少消耗1Ah才计算，避免误触发
            if (capUsed > 1) {
                calculateLearnedFactor(learningState.startTs, now, capUsed);
            }
            // 重置为idle，等待下次满充
            learningState.phase = 'idle';
            learningState.wasDischarging = false;
        }
        // 记录放电状态
        learningState.wasDischarging = current > 0.5;
    }
}

function calculateLearnedFactor(startTs, endTs, capUsed) {
    db.all(
        `SELECT lat, lon FROM gps_data WHERE ts >= ? AND ts <= ? AND fix = 1 ORDER BY ts ASC`,
        [startTs, endTs],
        (err, rows) => {
            if (err || !rows || rows.length < 2) {
                console.log(`📈 里程学习: GPS数据不足(${rows ? rows.length : 0}点), 跳过本次计算`);
                return;
            }
            let distance = 0;
            for (let i = 1; i < rows.length; i++) {
                distance += haversine(rows[i - 1].lat, rows[i - 1].lon, rows[i].lat, rows[i].lon);
            }
            if (distance < 0.5) {
                console.log(`📈 里程学习: 距离过短(${distance.toFixed(2)}km), 跳过本次计算`);
                return;
            }
            const learnedFactor = parseFloat((distance / capUsed).toFixed(2));
            // 加权平均：旧值70% + 新值30%，避免突变
            const oldFactor = rangeFactor;
            rangeFactor = parseFloat((oldFactor * 0.7 + learnedFactor * 0.3).toFixed(2));
            learningState.lastLearnedFactor = learnedFactor;
            learningState.lastLearnTs = Date.now();
            saveAppSetting('rangeFactor', String(rangeFactor));
            console.log(`📈 里程学习完成: 距离=${distance.toFixed(2)}km, 消耗=${capUsed.toFixed(2)}Ah, 学习基数=${learnedFactor}, 新基数=${rangeFactor}(旧=${oldFactor})`);
            // 持久化学习记录
            db.run(`INSERT INTO range_learning (ts, startTs, endTs, distance, capUsed, learnedFactor, oldFactor, newFactor) 
                    VALUES (?, ?, ?, ?, ?, ?, ?, ?)`, [
                Date.now(), startTs, endTs,
                parseFloat(distance.toFixed(2)), parseFloat(capUsed.toFixed(2)),
                learnedFactor, oldFactor, rangeFactor
            ]);
        }
    );
}

function saveAppSetting(key, value) {
    db.run(`INSERT INTO app_settings (key, value) VALUES (?, ?)
            ON CONFLICT(key) DO UPDATE SET value = ?`, [key, value, value]);
}

function loadAppSettings() {
    db.all(`SELECT key, value FROM app_settings`, [], (err, rows) => {
        if (err || !rows) return;
        rows.forEach(row => {
            if (row.key === 'rangeFactor') rangeFactor = parseFloat(row.value) || 2;
            if (row.key === 'learningEnabled') learningEnabled = row.value === 'true';
            if (row.key === 'capLearningEnabled') capLearningEnabled = row.value === 'true';
            if (row.key === 'calibratedCapacity') calibratedCapacity = parseFloat(row.value) || null;
            if (row.key === 'verifyCode') verifyCode = row.value || '1860';
            if (row.key === 'verifyEnabled') verifyEnabled = row.value === 'true';
        });
        console.log(`✅ 应用设置已加载: 里程基数=${rangeFactor}, 里程学习=${learningEnabled}, 容量校准=${capLearningEnabled}, 校准容量=${calibratedCapacity}, 验证码=${verifyCode}, 验证启用=${verifyEnabled}`);
    });
}

// ── 电池容量校准学习 ──
// 逻辑：满充后开始追踪放电，到再次充电时，用放电期间消耗的Ah作为实际容量
// 通过满充时的capRemain - 再次充电时的capRemain得到消耗容量
function updateCapacityLearning(data) {
    if (!capLearningEnabled) return;

    const current = data.current || 0;
    const isCharging = current < -0.5;
    const soc = data.soc || 0;
    const capRemain = data.capRemain || 0;
    const now = Date.now();

    if (capLearningState.phase === 'idle') {
        // 等待满充：SOC >= 99% 且正在充电
        if (soc >= 99 && isCharging) {
            capLearningState.phase = 'tracking';
            capLearningState.startTs = now;
            capLearningState.startCap = capRemain;
            console.log(`🔋 容量校准: 检测到满充, 开始追踪放电, cap=${capRemain}Ah`);
        }
    } else if (capLearningState.phase === 'tracking') {
        // 追踪中：检测充电再次开始（放电周期结束）
        if (isCharging && capLearningState.wasDischarging) {
            const capUsed = capLearningState.startCap - capRemain;
            // 至少消耗5Ah才计算，避免误触发
            if (capUsed > 5) {
                // 加权更新：旧值70% + 新值30%
                const oldCap = calibratedCapacity !== null ? calibratedCapacity : capLearningState.startCap;
                const newCap = parseFloat((oldCap * 0.7 + capUsed * 0.3).toFixed(2));
                calibratedCapacity = newCap;
                capLearningState.lastLearnedCapacity = parseFloat(capUsed.toFixed(2));
                capLearningState.lastLearnTs = now;
                saveAppSetting('calibratedCapacity', String(newCap));
                console.log(`🔋 容量校准完成: 消耗=${capUsed.toFixed(2)}Ah, 学习容量=${capUsed.toFixed(2)}Ah, 新校准容量=${newCap}Ah(旧=${oldCap}Ah)`);
            }
            capLearningState.phase = 'idle';
            capLearningState.wasDischarging = false;
        }
        capLearningState.wasDischarging = current > 0.5;
    }
}

const alarmThresholds = {
    maxCellV: 3.65,
    minCellV: 2.80,
    maxTemp: 60,
    minSOC: 20,
    deltaCellV: 0.05
};

function checkAlarms(data) {
    const now = Date.now();

    if (data.cellVoltages) {
        data.cellVoltages.forEach((v, idx) => {
            if (v >= alarmThresholds.maxCellV) {
                addAlarm('critical', `电芯 C${String(idx + 1).padStart(2, '0')} 过压: ${v.toFixed(3)}V`);
            } else if (v > 0 && v <= alarmThresholds.minCellV) {
                addAlarm('critical', `电芯 C${String(idx + 1).padStart(2, '0')} 欠压: ${v.toFixed(3)}V`);
            }
        });

        if (data.deltaCellV && data.deltaCellV >= alarmThresholds.deltaCellV) {
            addAlarm('warning', `单体压差过大: ${(data.deltaCellV * 1000).toFixed(0)}mV`);
        }
    }

    const maxTemp = Math.max(data.temp1 || 0, data.temp2 || 0, data.mosTemp || 0);
    if (maxTemp >= alarmThresholds.maxTemp) {
        addAlarm('critical', `温度过高: ${maxTemp.toFixed(1)}℃`);
    }

    if (data.soc !== undefined && data.soc <= alarmThresholds.minSOC) {
        addAlarm('warning', `SOC过低: ${data.soc}%`);
    }
}

function addAlarm(level, message) {
    db.get(`SELECT id FROM alarms WHERE ts > ? AND message = ?`, [Date.now() - 300000, message], (err, row) => {
        if (!row) {
            db.run(`INSERT INTO alarms (ts, level, message) VALUES (?, ?, ?)`, [Date.now(), level, message]);
            console.log(`🚨 [${level.toUpperCase()}] ${message}`);
        }
    });
}

function publishHADiscovery() {
    const prefix = config.mqtt.haDiscoveryPrefix;
    const device = {
        identifiers: ['jk_bms'],
        name: 'JK BMS',
        model: 'JK-BMS 4G',
        manufacturer: 'JK'
    };

    const sensors = [
        { name: 'bms_total_voltage', type: 'sensor', icon: 'mdi:battery', unit: 'V', state_class: 'measurement' },
        { name: 'bms_current', type: 'sensor', icon: 'mdi:current-ac', unit: 'A', state_class: 'measurement' },
        { name: 'bms_power', type: 'sensor', icon: 'mdi:power', unit: 'W', state_class: 'measurement' },
        { name: 'bms_soc', type: 'sensor', icon: 'mdi:battery', unit: '%', state_class: 'measurement', device_class: 'battery' },
        { name: 'bms_soh', type: 'sensor', icon: 'mdi:heart-pulse', unit: '%', state_class: 'measurement' },
        { name: 'bms_capacity', type: 'sensor', icon: 'mdi:battery-charging', unit: 'Ah', state_class: 'measurement' },
        { name: 'bms_temp1', type: 'sensor', icon: 'mdi:thermometer', unit: '°C', state_class: 'measurement', device_class: 'temperature' },
        { name: 'bms_temp2', type: 'sensor', icon: 'mdi:thermometer', unit: '°C', state_class: 'measurement', device_class: 'temperature' },
        { name: 'bms_mos_temp', type: 'sensor', icon: 'mdi:thermometer', unit: '°C', state_class: 'measurement', device_class: 'temperature' },
        { name: 'bms_cell_count', type: 'sensor', icon: 'mdi:battery-heart', unit: '' },
        { name: 'bms_max_cell_v', type: 'sensor', icon: 'mdi:battery-high', unit: 'V', state_class: 'measurement' },
        { name: 'bms_min_cell_v', type: 'sensor', icon: 'mdi:battery-low', unit: 'V', state_class: 'measurement' },
        { name: 'bms_delta_cell_v', type: 'sensor', icon: 'mdi:battery-alert', unit: 'V', state_class: 'measurement' },
        { name: 'bms_cycle_count', type: 'sensor', icon: 'mdi:refresh', unit: '' },
        { name: 'bms_runtime', type: 'sensor', icon: 'mdi:clock', unit: 's', state_class: 'total_increasing' },
        { name: 'bms_charge_status', type: 'binary_sensor', icon: 'mdi:battery-charging', device_class: 'battery_charging' },
        { name: 'bms_balancer_status', type: 'binary_sensor', icon: 'mdi:activity', device_class: 'running' }
    ];

    sensors.forEach(sensor => {
        const configTopic = `${prefix}/${sensor.type}/${sensor.name}/config`;
        const configPayload = {
            name: sensor.name.replace('bms_', '').replace(/_/g, ' '),
            state_topic: `jk_bms/${sensor.name}`,
            unit_of_measurement: sensor.unit,
            icon: sensor.icon,
            device_class: sensor.device_class,
            state_class: sensor.state_class,
            device: device
        };
        mqttClient.publish(configTopic, JSON.stringify(configPayload), { retain: true });
    });

    for (let i = 1; i <= 32; i++) {
        const cellName = `bms_cell_${i}_voltage`;
        const configTopic = `${prefix}/sensor/${cellName}/config`;
        const configPayload = {
            name: `Cell ${i} Voltage`,
            state_topic: `jk_bms/${cellName}`,
            unit_of_measurement: 'V',
            icon: 'mdi:battery-charging',
            state_class: 'measurement',
            device: device
        };
        mqttClient.publish(configTopic, JSON.stringify(configPayload), { retain: true });
    }

    console.log('✅ HA MQTT发现配置已发布');
}

function publishHAMetrics(data) {
    mqttClient.publish('jk_bms/bms_total_voltage', String(data.totalVoltage));
    mqttClient.publish('jk_bms/bms_current', String(data.current));
    mqttClient.publish('jk_bms/bms_power', String(data.power));
    mqttClient.publish('jk_bms/bms_soc', String(data.soc));
    mqttClient.publish('jk_bms/bms_soh', String(data.soh));
    mqttClient.publish('jk_bms/bms_capacity', String(data.capRemain));
    mqttClient.publish('jk_bms/bms_temp1', String(data.temp1));
    mqttClient.publish('jk_bms/bms_temp2', String(data.temp2));
    mqttClient.publish('jk_bms/bms_mos_temp', String(data.mosTemp));
    mqttClient.publish('jk_bms/bms_cell_count', String(data.cellCount));
    mqttClient.publish('jk_bms/bms_max_cell_v', String(data.maxCellV));
    mqttClient.publish('jk_bms/bms_min_cell_v', String(data.minCellV));
    mqttClient.publish('jk_bms/bms_delta_cell_v', String(data.deltaCellV));
    mqttClient.publish('jk_bms/bms_cycle_count', String(data.cycleCount));
    mqttClient.publish('jk_bms/bms_runtime', String(data.runtimeSec));
    mqttClient.publish('jk_bms/bms_charge_status', data.chargeMOS ? 'ON' : 'OFF');
    mqttClient.publish('jk_bms/bms_balancer_status', data.balancerOn ? 'ON' : 'OFF');

    if (data.cellVoltages) {
        data.cellVoltages.forEach((v, idx) => {
            if (v > 0) {
                mqttClient.publish(`jk_bms/bms_cell_${idx + 1}_voltage`, String(v));
            }
        });
    }
}

function publishHAGPS(data) {
    mqttClient.publish('jk_bms/gps_lon', String(data.lon));
    mqttClient.publish('jk_bms/gps_lat', String(data.lat));
    mqttClient.publish('jk_bms/gps_speed', String(data.speed));
    mqttClient.publish('jk_bms/gps_type', data.type);
}

app.use(express.static(__dirname));
app.use(express.json());

app.get('/', (req, res) => {
    res.redirect('/dashboard.html');
});

// 为数据库行添加衍生字段
function enrichBMSRow(row) {
    if (!row) return row;
    row.cellVoltages = row.cellVoltages ? JSON.parse(row.cellVoltages) : [];
    row.cellResist = row.cellResist ? JSON.parse(row.cellResist) : [];
    const validV = row.cellVoltages.filter(v => v > 0);
    if (validV.length > 0) {
        row.maxCellV = Math.max(...validV);
        row.minCellV = Math.min(...validV);
        row.avgCellV = parseFloat((validV.reduce((a, b) => a + b, 0) / validV.length).toFixed(3));
        row.deltaCellV = parseFloat((row.maxCellV - row.minCellV).toFixed(4));
    }
    if (row.totalVoltage && row.current) {
        row.power = parseFloat((row.totalVoltage * row.current).toFixed(1));
    }
    return row;
}

app.get('/api/bms/current', (req, res) => {
    if (currentBMSData) {
        res.json(currentBMSData);
    } else {
        db.get(`SELECT * FROM bms_data ORDER BY id DESC LIMIT 1`, (err, row) => {
            if (err) {
                res.status(500).json({ error: err.message });
            } else if (row) {
                res.json(enrichBMSRow(row));
            } else {
                res.json(null);
            }
        });
    }
});

app.get('/api/bms/latest', (req, res) => {
    db.get(`SELECT * FROM bms_data ORDER BY id DESC LIMIT 1`, (err, row) => {
        if (err) {
            res.status(500).json({ error: err.message });
        } else if (row) {
            res.json(enrichBMSRow(row));
        } else {
            res.json(null);
        }
    });
});

app.get('/api/bms/history', (req, res) => {
    const hours = Math.min(parseInt(req.query.hours || 24) || 24, 720);
    const limit = Math.min(parseInt(req.query.limit || 500) || 500, 5000);
    const since = Date.now() - hours * 3600 * 1000;

    db.all(`SELECT * FROM bms_data WHERE ts >= ? ORDER BY id DESC LIMIT ?`, [since, limit], (err, rows) => {
        if (err) {
            res.status(500).json({ error: err.message });
        } else {
            rows.forEach(row => enrichBMSRow(row));
            res.json({ data: rows });
        }
    });
});

app.get('/api/bms/cells/history', (req, res) => {
    const hours = Math.min(parseInt(req.query.hours || 6) || 6, 720);
    const limit = Math.min(parseInt(req.query.limit || 500) || 500, 5000);
    const since = Date.now() - hours * 3600 * 1000;

    db.all(`SELECT ts, cellVoltages FROM bms_data WHERE ts >= ? ORDER BY id DESC LIMIT ?`, [since, limit], (err, rows) => {
        if (err) {
            res.status(500).json({ error: err.message });
        } else {
            rows.forEach(row => {
                row.voltages = row.cellVoltages ? JSON.parse(row.cellVoltages) : [];
            });
            res.json({ data: rows });
        }
    });
});

function wgs84ToGcj02(wgsLat, wgsLng) {
    const PI = Math.PI;
    const a = 6378137.0;
    const ee = 0.00669342162296594323;
    if (!(wgsLng > 73.66 && wgsLng < 135.05 && wgsLat > 3.86 && wgsLat < 53.55)) {
        return { lat: wgsLat, lng: wgsLng };
    }
    let dLat = _transformLat(wgsLng - 105.0, wgsLat - 35.0);
    let dLng = _transformLng(wgsLng - 105.0, wgsLat - 35.0);
    const radLat = wgsLat / 180.0 * PI;
    let magic = Math.sin(radLat);
    magic = 1 - ee * magic * magic;
    const sqrtMagic = Math.sqrt(magic);
    dLat = (dLat * 180.0) / ((a * (1 - ee)) / (magic * sqrtMagic) * PI);
    dLng = (dLng * 180.0) / (a / sqrtMagic * Math.cos(radLat) * PI);
    return { lat: wgsLat + dLat, lng: wgsLng + dLng };
}

function _transformLat(x, y) {
    let ret = -100.0 + 2.0 * x + 3.0 * y + 0.2 * y * y + 0.1 * x * y + 0.2 * Math.sqrt(Math.abs(x));
    ret += (20.0 * Math.sin(6.0 * x * Math.PI) + 20.0 * Math.sin(2.0 * x * Math.PI)) * 2.0 / 3.0;
    ret += (20.0 * Math.sin(y * Math.PI) + 40.0 * Math.sin(y / 3.0 * Math.PI)) * 2.0 / 3.0;
    ret += (160.0 * Math.sin(y / 12.0 * Math.PI) + 320 * Math.sin(y * Math.PI / 30.0)) * 2.0 / 3.0;
    return ret;
}

function _transformLng(x, y) {
    let ret = 300.0 + x + 2.0 * y + 0.1 * x * x + 0.1 * x * y + 0.1 * Math.sqrt(Math.abs(x));
    ret += (20.0 * Math.sin(6.0 * x * Math.PI) + 20.0 * Math.sin(2.0 * x * Math.PI)) * 2.0 / 3.0;
    ret += (20.0 * Math.sin(x * Math.PI) + 40.0 * Math.sin(x / 3.0 * Math.PI)) * 2.0 / 3.0;
    ret += (150.0 * Math.sin(x / 12.0 * Math.PI) + 300.0 * Math.sin(x / 30.0 * Math.PI)) * 2.0 / 3.0;
    return ret;
}

function haversine(lat1, lon1, lat2, lon2) {
    const R = 6371;
    const dLat = (lat2 - lat1) * Math.PI / 180;
    const dLon = (lon2 - lon1) * Math.PI / 180;
    const a = Math.sin(dLat / 2) ** 2 +
        Math.cos(lat1 * Math.PI / 180) * Math.cos(lat2 * Math.PI / 180) *
        Math.sin(dLon / 2) ** 2;
    return R * 2 * Math.atan2(Math.sqrt(a), Math.sqrt(1 - a));
}

function formatTrackData(rows) {
    return rows.map(row => {
        const gcj = wgs84ToGcj02(row.lat, row.lon);
        return {
            id: row.id,
            timestamp: row.ts,
            lat: row.lat,
            lng: row.lon,
            gcjLat: gcj.lat,
            gcjLng: gcj.lng,
            speed: row.speed,
            type: row.type,
            fix: row.fix,
            voltage: currentBMSData?.totalVoltage || null,
            current: currentBMSData?.current || null
        };
    });
}

app.get('/api/track', (req, res) => {
    const hours = Math.min(parseInt(req.query.hours || 72) || 72, 720);
    const type = req.query.type;
    const limit = parseInt(req.query.limit) || 0;
    const since = Date.now() - hours * 3600 * 1000;

    let sql = `SELECT * FROM gps_data WHERE ts >= ?`;
    const params = [since];

    if (type === 'gps' || type === 'jzdw') {
        sql += ` AND type = ?`;
        params.push(type);
    }

    if (limit > 0) {
        sql += ` ORDER BY ts DESC LIMIT ?`;
        params.push(limit);
    } else {
        sql += ` ORDER BY ts ASC`;
    }

    db.all(sql, params, (err, rows) => {
        if (err) {
            res.status(500).json({ error: err.message });
        } else {
            const data = formatTrackData(rows);
            if (limit > 0) data.reverse();
            res.json({ data });
        }
    });
});

app.get('/api/track/dates', (req, res) => {
    const hours = Math.min(parseInt(req.query.hours || 72) || 72, 720);
    const since = Date.now() - hours * 3600 * 1000;

    db.all(`SELECT ts, lat, lon FROM gps_data WHERE ts >= ? AND lat IS NOT NULL AND lon IS NOT NULL ORDER BY ts ASC`, [since], (err, rows) => {
        if (err) {
            res.status(500).json({ error: err.message });
            return;
        }

        const grouped = {};
        rows.forEach(row => {
            const date = new Date(row.ts + 8 * 3600 * 1000).toISOString().slice(0, 10);
            if (!grouped[date]) grouped[date] = [];
            grouped[date].push({ lat: row.lat, lon: row.lon });
        });

        const dates = Object.keys(grouped).sort((a, b) => b.localeCompare(a)).map(date => {
            const points = grouped[date];
            let distance = 0;
            for (let i = 1; i < points.length; i++) {
                distance += haversine(points[i - 1].lat, points[i - 1].lon, points[i].lat, points[i].lon);
            }
            return { date, distance: parseFloat(distance.toFixed(2)) };
        });

        res.json({ dates });
    });
});

app.get('/api/charge-cycles', (req, res) => {
    const days = Math.min(parseInt(req.query.days || 30) || 30, 365);
    const since = Date.now() - days * 24 * 3600 * 1000;

    db.all(`SELECT * FROM charge_cycles WHERE startTime >= ? ORDER BY id DESC`, [since], (err, rows) => {
        if (err) {
            res.status(500).json({ error: err.message });
        } else {
            res.json({ data: rows });
        }
    });
});

app.get('/api/alarms', (req, res) => {
    const hours = Math.min(parseInt(req.query.hours || 24) || 24, 720);
    const level = req.query.level;
    const since = Date.now() - hours * 3600 * 1000;

    let query = `SELECT * FROM alarms WHERE ts >= ?`;
    let params = [since];

    if (level) {
        query += ` AND level = ?`;
        params.push(level);
    }

    query += ` ORDER BY id DESC`;

    db.all(query, params, (err, rows) => {
        if (err) {
            res.status(500).json({ error: err.message });
        } else {
            res.json({ data: rows });
        }
    });
});

app.post('/api/bms/switch', (req, res) => {
    const { type, enabled } = req.body;

    if (!type || !['charge', 'discharge', 'balance', 'relay'].includes(type)) {
        return res.status(400).json({ error: 'Invalid switch type' });
    }

    const cmdMap = {
        charge: enabled ? 'chargeon' : 'chargeoff',
        discharge: enabled ? 'dischargeon' : 'dischargeoff',
        balance: enabled ? 'balanceon' : 'balanceoff',
        relay: enabled ? 'relayon' : 'relayoff'
    };

    const cmd = cmdMap[type];

    if (!mqttClient.connected) {
        return res.status(503).json({ error: 'MQTT not connected' });
    }

    mqttClient.publish(config.mqtt.controlTopic, cmd, (err) => {
        if (err) {
            console.error('❌ 发送开关指令失败:', err);
            res.status(500).json({ error: 'Failed to send command' });
        } else {
            console.log(`✅ 发送开关指令: ${cmd}`);
            res.json({ success: true, command: cmd });
        }
    });
});

// ── BMS原始帧发送频率设置 ──
app.get('/api/bms/sendfreq', (req, res) => {
    res.json(currentSendFreq);
});

app.post('/api/bms/sendfreq', (req, res) => {
    const { mode, interval } = req.body;

    if (!mode || !['current', 'static'].includes(mode)) {
        return res.status(400).json({ error: 'Invalid mode. Use "current" or "static"' });
    }

    const val = parseInt(interval);
    if (isNaN(val) || val < (mode === 'current' ? 500 : 1000)) {
        return res.status(400).json({ error: `Interval too small. Min: ${mode === 'current' ? 500 : 1000}ms` });
    }

    if (!mqttClient.connected) {
        currentSendFreq[mode] = val;
        console.log(`⚠️ MQTT未连接, 发送频率已保存到内存: ${mode}=${val}ms (待MQTT恢复后下发)`);
        return res.json({ success: true, command: null, current: currentSendFreq.current, static: currentSendFreq.static, warning: 'MQTT未连接, 已保存待下发' });
    }

    const cmd = `sendfreq,${mode},${val}`;
    mqttClient.publish(config.mqtt.controlTopic, cmd, (err) => {
        if (err) {
            console.error('❌ 发送频率设置失败:', err);
            res.status(500).json({ error: 'Failed to send command' });
        } else {
            console.log(`✅ 发送频率设置: ${cmd}`);
            currentSendFreq[mode] = val;
            res.json({ success: true, command: cmd, current: currentSendFreq.current, static: currentSendFreq.static });
        }
    });
});

// ── 自动均衡控制 ──
app.get('/api/bms/autobal', (req, res) => {
    res.json(currentAutoBalance);
});

app.post('/api/bms/autobal', (req, res) => {
    const { mode, enabled } = req.body;

    if (!mode || !['charge', 'static'].includes(mode)) {
        return res.status(400).json({ error: 'Invalid mode. Use "charge" or "static"' });
    }

    if (typeof enabled !== 'boolean') {
        return res.status(400).json({ error: 'enabled must be boolean' });
    }

    if (!mqttClient.connected) {
        return res.status(503).json({ error: 'MQTT not connected' });
    }

    const cmd = `autobal,${mode},${enabled ? 'on' : 'off'}`;
    mqttClient.publish(config.mqtt.controlTopic, cmd, (err) => {
        if (err) {
            console.error('❌ 自动均衡开关设置失败:', err);
            res.status(500).json({ error: 'Failed to send command' });
        } else {
            console.log(`✅ 自动均衡开关设置: ${cmd}`);
            currentAutoBalance[mode] = enabled;
            res.json({ success: true, command: cmd });
        }
    });
});

app.post('/api/bms/autobal/volt', (req, res) => {
    const { mode, volt } = req.body;

    if (!mode || !['charge', 'static'].includes(mode)) {
        return res.status(400).json({ error: 'Invalid mode. Use "charge" or "static"' });
    }

    const v = parseFloat(volt);
    if (isNaN(v) || v < 2.0 || v > 5.0) {
        return res.status(400).json({ error: 'Volt must be 2.0-5.0' });
    }

    if (!mqttClient.connected) {
        return res.status(503).json({ error: 'MQTT not connected' });
    }

    const cmd = `autobal,volt,${mode},${v.toFixed(2)}`;
    mqttClient.publish(config.mqtt.controlTopic, cmd, (err) => {
        if (err) {
            console.error('❌ 自动均衡阈值设置失败:', err);
            res.status(500).json({ error: 'Failed to send command' });
        } else {
            console.log(`✅ 自动均衡阈值设置: ${cmd}`);
            currentAutoBalance[mode + 'Volt'] = v;
            res.json({ success: true, command: cmd });
        }
    });
});

// ── 里程基数与自动学习 ──
app.get('/api/range/config', (req, res) => {
    res.json({
        factor: rangeFactor,
        learningEnabled: learningEnabled,
        learningPhase: learningState.phase,
        lastLearnedFactor: learningState.lastLearnedFactor,
        lastLearnTs: learningState.lastLearnTs
    });
});

app.post('/api/range/config', (req, res) => {
    const { factor, learningEnabled: learn } = req.body;

    if (factor !== undefined) {
        const f = parseFloat(factor);
        if (isNaN(f) || f < 0.1 || f > 20) {
            return res.status(400).json({ error: '基数范围: 0.1 ~ 20' });
        }
        rangeFactor = f;
        saveAppSetting('rangeFactor', String(f));
    }

    if (learn !== undefined) {
        learningEnabled = !!learn;
        saveAppSetting('learningEnabled', String(learningEnabled));
        // 关闭学习时重置状态
        if (!learningEnabled) {
            learningState.phase = 'idle';
            learningState.wasDischarging = false;
        }
        console.log(`📈 里程自动学习: ${learningEnabled ? '已开启' : '已关闭'}`);
    }

    res.json({
        success: true,
        factor: rangeFactor,
        learningEnabled: learningEnabled
    });
});

// ── 电池容量校准 ──
app.get('/api/capacity/config', (req, res) => {
    res.json({
        learningEnabled: capLearningEnabled,
        calibratedCapacity: calibratedCapacity,
        learningPhase: capLearningState.phase,
        lastLearnedCapacity: capLearningState.lastLearnedCapacity,
        lastLearnTs: capLearningState.lastLearnTs
    });
});

app.post('/api/capacity/config', (req, res) => {
    const { learningEnabled: learn, resetCalibration } = req.body;

    if (learn !== undefined) {
        capLearningEnabled = !!learn;
        saveAppSetting('capLearningEnabled', String(capLearningEnabled));
        if (!capLearningEnabled) {
            capLearningState.phase = 'idle';
            capLearningState.wasDischarging = false;
        }
        console.log(`🔋 容量校准学习: ${capLearningEnabled ? '已开启' : '已关闭'}`);
    }

    if (resetCalibration) {
        calibratedCapacity = null;
        saveAppSetting('calibratedCapacity', '');
        capLearningState.phase = 'idle';
        capLearningState.wasDischarging = false;
        console.log('🔋 容量校准已重置');
    }

    res.json({
        success: true,
        learningEnabled: capLearningEnabled,
        calibratedCapacity: calibratedCapacity
    });
});

// ── 开关验证码 ──
app.get('/api/verify/config', (req, res) => {
    res.json({
        enabled: verifyEnabled,
        code: verifyCode
    });
});

app.post('/api/verify/config', (req, res) => {
    const { enabled, code } = req.body;

    if (enabled !== undefined) {
        verifyEnabled = !!enabled;
        saveAppSetting('verifyEnabled', String(verifyEnabled));
        console.log(`🔐 验证码开关: ${verifyEnabled ? '已启用' : '已关闭'}`);
    }

    if (code !== undefined) {
        const c = String(code).trim();
        if (!/^\d{1,4}$/.test(c)) {
            return res.status(400).json({ error: '验证码必须是1-4位数字' });
        }
        verifyCode = c;
        saveAppSetting('verifyCode', verifyCode);
        console.log(`🔐 验证码已更新: ${verifyCode}`);
    }

    res.json({
        success: true,
        enabled: verifyEnabled,
        code: verifyCode
    });
});

app.post('/api/verify/check', (req, res) => {
    const { code } = req.body;
    if (!verifyEnabled) {
        return res.json({ success: true, message: '验证码未启用' });
    }
    if (String(code).trim() === verifyCode) {
        res.json({ success: true });
    } else {
        res.status(403).json({ success: false, error: '验证码错误' });
    }
});

app.get('/api/health', (req, res) => {
    res.json({
        status: 'ok',
        mqtt: mqttClient.connected,
        clients: wsClients.length,
        timestamp: Date.now()
    });
});

server.listen(config.port, () => {
    console.log(`🚀 服务器运行在 http://localhost:${config.port}`);
    console.log(`📡 WebSocket: ws://localhost:${config.port}/ws/bms`);
    console.log(`🌐 前端面板: http://localhost:${config.port}/dashboard.html`);
});

process.on('SIGINT', () => {
    console.log('\n正在关闭服务器...');
    mqttClient.end();
    db.close();
    server.close();
    process.exit(0);
});
