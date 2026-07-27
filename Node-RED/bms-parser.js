function hexToBytes(hex){
    const bytes = [];
    let i = 0;
    while(i < hex.length){
        if(hex[i] === '!' && i+1 < hex.length){
            const end = hex.indexOf('!', i+1);
            if(end > i+1){
                const count = parseInt(hex.substring(i+1, end));
                if(!isNaN(count) && count > 0){
                    for(let j=0;j<count;j++) bytes.push(0);
                }
                i = end + 1;
                continue;
            }
        }
        if(i+1 < hex.length){
            bytes.push(parseInt(hex.substr(i,2),16));
            i += 2;
        } else {
            break;
        }
    }
    return bytes;
}

function get16(b,i){
    if(i+1 >= b.length) return 0;
    return ((b[i+1]<<8)|b[i])>>>0;
}

function get32(b,i){
    if(i+3 >= b.length) return 0;
    return ((get16(b,i+2)<<16)|get16(b,i))>>>0;
}

function getS16(b,i){
    const v = get16(b,i);
    return v&0x8000 ? v-65536 : v;
}

function getS32(b,i){
    const v = get32(b,i);
    return v&0x80000000 ? v-4294967296 : v;
}

function countBits(n){
    let c=0;
    for(let i=0;i<32;i++){ if(n&(1<<i)) c++; }
    return c;
}

function parseBMSRaw(hex){
    const b = hexToBytes(hex);
    if(b.length<130) return null;
    if(b[0]!==0x55||b[1]!==0xAA||b[2]!==0xEB||b[3]!==0x90) return null;

    let crc=0;
    for(let i=0;i<b.length-1;i++) crc+=b[i];
    crc&=0xFF;
    if(crc!==b[b.length-1]){
        console.warn('BMS CRC mismatch: calc=0x'+crc.toString(16)+' recv=0x'+b[b.length-1].toString(16));
        return null;
    }

    const ftype = b[4];
    if(ftype===0x02) return parseJK02CellInfo(b);
    if(ftype===0x01) return parseJK01Settings(b);
    return null;
}

function parseJK01Settings(b){
    const chargeMOS = b[118] > 0;
    const dischargeMOS = b[122] > 0;
    const balancerOn = b[126] > 0;
    const nominalCapRaw = get32(b, 130);
    const capNominal = parseFloat((nominalCapRaw * 0.001).toFixed(2));
    const capNominalValid = capNominal >= 1 && capNominal <= 1000;

    return {
        frameType: 0x01,
        chargeMOS,
        dischargeMOS,
        balancerOn,
        capNominal: capNominalValid ? capNominal : null,
        capNominalValid
    };
}

function parseJK02CellInfo(b){
    const bm24 = (b[57]<<24)|(b[56]<<16)|(b[55]<<8)|b[54];
    const bm32 = (b[73]<<24)|(b[72]<<16)|(b[71]<<8)|b[70];

    const n24 = countBits(bm24);
    const n32 = countBits(bm32);

    const avg24 = get16(b, 58) * 0.001;
    const avg32 = get16(b, 74) * 0.001;
    const isAvg24valid = avg24 >= 2.0 && avg24 <= 5.0;
    const isAvg32valid = avg32 >= 2.0 && avg32 <= 5.0;

    let is32S, cellCount, totalCells, offset, off2;

    if(isAvg32valid && !isAvg24valid){
        is32S = true; cellCount = n32; totalCells = 32; offset = 16; off2 = 32;
    } else if(isAvg24valid && !isAvg32valid){
        is32S = false; cellCount = n24; totalCells = 24; offset = 0; off2 = 0;
    } else if(n32 > 0 && n24 === 0){
        is32S = true; cellCount = n32; totalCells = 32; offset = 16; off2 = 32;
    } else if(n24 > 0 && n32 === 0){
        is32S = false; cellCount = n24; totalCells = 24; offset = 0; off2 = 0;
    } else {
        let voltCells = 0;
        for(let i=0;i<32;i++){
            const v = get16(b,6+i*2)*0.001;
            if(v >= 2.0 && v <= 5.0) voltCells++;
        }
        if(Math.abs(n32-voltCells) <= Math.abs(n24-voltCells)){
            is32S = true; cellCount = n32; totalCells = 32; offset = 16; off2 = 32;
        } else {
            is32S = false; cellCount = n24; totalCells = 24; offset = 0; off2 = 0;
        }
    }
    if(cellCount===0) cellCount=16;

    const cellVoltages=[];
    for(let i=0;i<totalCells;i++){
        cellVoltages.push(parseFloat((get16(b,6+i*2)*0.001).toFixed(3)));
    }

    const cellResist=[];
    for(let i=0;i<totalCells;i++){
        cellResist.push(parseFloat((get16(b,64+offset+i*2)*0.001).toFixed(3)));
    }

    const totalVoltage = parseFloat((get32(b,118+off2)*0.001).toFixed(3));
    const current = parseFloat((getS32(b,126+off2)*0.001).toFixed(2));
    const power = parseFloat((totalVoltage*current).toFixed(1));

    const temp1 = parseFloat((getS16(b,130+off2)*0.1).toFixed(1));
    const temp2 = parseFloat((getS16(b,132+off2)*0.1).toFixed(1));
    const mosTemp = is32S
      ? parseFloat((getS16(b,112+off2)*0.1).toFixed(1))
      : parseFloat((getS16(b,134+off2)*0.1).toFixed(1));

    const errors = is32S
      ? get16(b,134+off2)
      : get16(b,136+off2);

    const balanceCurr = parseFloat((getS16(b,138+off2)*0.001).toFixed(3));
    const balancingAction = b[140+off2];
    const soc = b[141+off2];
    const capRemain = parseFloat((get32(b,142+off2)*0.001).toFixed(2));
    const capNominal = parseFloat((get32(b,146+off2)*0.001).toFixed(2));
    const cycleCount = get32(b,150+off2);
    const cycleCap = parseFloat((get32(b,154+off2)*0.001).toFixed(3));
    const soh = b[158+off2];
    const runtimeSec = get32(b,162+off2);
    const days = Math.floor(runtimeSec/86400);
    const hrs = Math.floor((runtimeSec%86400)/3600);
    const mins = Math.floor((runtimeSec%3600)/60);
    const runtimeStr = days+'d '+String(hrs).padStart(2,'0')+'h '+String(mins).padStart(2,'0')+'m';

    const chargeMOS = b[166+off2] > 0;
    const dischargeMOS = b[167+off2] > 0;
    const balancerOn = b[169+off2] > 0;
    const heating = is32S ? (b[183+off2] > 0) : false;
    const heatCurr = is32S ? parseFloat((getS16(b,204+off2)*0.001).toFixed(3)) : 0;

    return {
        cellCount, totalCells,
        cellVoltages, cellResist,
        totalVoltage, current, power,
        temp1, temp2, mosTemp,
        errors, balanceCurr, balancingAction,
        soc, capRemain, capNominal,
        cycleCount, cycleCap, soh,
        runtimeStr, runtimeSec,
        chargeMOS, dischargeMOS, balancerOn,
        heating, heatCurr,
        frameCounter: b[5], is32S
    };
}

function parseTextMessage(txt) {
    if (txt.startsWith('gps:')) {
        const body = txt.substring(4);
        const p = body.split(',');
        if (p.length < 2) {
            return { type: 'gps', data: { fix: false } };
        }
        const lon = parseFloat(p[0]);
        const lat = parseFloat(p[1]);
        const speed = parseFloat(p[2] || 0);
        if (isNaN(lon) || isNaN(lat) || lon <= 0 || lat <= 0) {
            return { type: 'gps', data: { fix: false } };
        }
        return { type: 'gps', data: { fix: true, lon, lat, speed } };
    }

    if (txt.startsWith('lbs:')) {
        const body = txt.substring(4);
        const p = body.split(',');
        if (p.length < 2) {
            return { type: null, data: null };
        }
        const lon = parseFloat(p[0]);
        const lat = parseFloat(p[1]);
        if (isNaN(lon) || isNaN(lat) || lon <= 0 || lat <= 0) {
            return { type: null, data: null };
        }
        return { type: 'jzdw', data: { lon, lat, time: Date.now() } };
    }

    const jzdwMatch = txt.match(/^(\d+\.\d+)_(\d+\.\d+)$/);
    if (jzdwMatch) {
        const lon = parseFloat(jzdwMatch[1]);
        const lat = parseFloat(jzdwMatch[2]);
        if (!isNaN(lon) && !isNaN(lat) && lon > 0 && lat > 0 && lon < 180 && lat < 90) {
            return { type: 'jzdw', data: { lon, lat, time: Date.now() } };
        }
    }

    if (txt.startsWith('bms:raw,')) {
        const hex = txt.substring(8);
        const data = parseBMSRaw(hex);
        return { type: 'bms', data };
    }

    if (txt.startsWith('b:r,')) {
        const hex = txt.substring(4);
        const data = parseBMSRaw(hex);
        return { type: 'bms', data };
    }

    if (txt.startsWith('relay:on')) {
        return { type: 'relay', data: { enabled: true } };
    }

    if (txt.startsWith('relay:off')) {
        return { type: 'relay', data: { enabled: false } };
    }

    if (txt.startsWith('relaystatus:')) {
        const body = txt.substring(12);
        const p = body.split(',');
        return { type: 'relay', data: { enabled: p[0] === 'on' } };
    }

    if (txt.startsWith('switch:')) {
        const parts = txt.substring(8).split(':');
        if (parts.length >= 2) {
            const swType = parts[0];
            const swState = parts[1];
            if (['charge', 'discharge', 'balance'].includes(swType)) {
                const keyMap = { charge: 'chargeMOS', discharge: 'dischargeMOS', balance: 'balancerOn' };
                if (swState === 'error') {
                    return { type: 'switch', data: { key: keyMap[swType], enabled: null, error: true } };
                }
                return { type: 'switch', data: { key: keyMap[swType], enabled: swState === 'on' } };
            }
        }
    }

    if (txt.startsWith('sendfreq:')) {
        const body = txt.substring(9);
        const result = {};
        const pairs = body.split(',');
        for (const pair of pairs) {
            const kv = pair.split('=');
            if (kv.length === 2) {
                result[kv[0]] = parseInt(kv[1]);
            }
        }
        return { type: 'sendfreq', data: result };
    }

    // 自动均衡状态回复
    // 格式1: autobal:charge=on,charge_volt=3.40,static=off,static_volt=3.00（查询回复）
    // 格式2: autobal:charge,on,3.40（开关操作回复）
    // 格式3: autobal:static,off,3.00
    // 格式4: autobal:volt,charge,3.40
    // 格式5: autobal:volt,static,3.00
    // 格式6: autobal:error,xxx
    if (txt.startsWith('autobal:')) {
        const body = txt.substring(8);

        // 查询回复格式: charge=on,charge_volt=3.40,static=off,static_volt=3.00
        if (body.includes('=')) {
            const result = {};
            const pairs = body.split(',');
            for (const pair of pairs) {
                const kv = pair.split('=');
                if (kv.length === 2) {
                    const key = kv[0].trim();
                    const val = kv[1].trim();
                    if (key.endsWith('_volt')) {
                        result[key] = parseFloat(val);
                    } else {
                        result[key] = val === 'on';
                    }
                }
            }
            return { type: 'autobal', data: result };
        }

        // 操作回复格式: charge,on,3.40 或 static,off,3.00 或 volt,charge,3.40
        const parts = body.split(',');
        if (parts.length >= 2) {
            const result = {};
            if (parts[0] === 'charge' || parts[0] === 'static') {
                result[parts[0]] = parts[1] === 'on';
                if (parts[2]) result[parts[0] + '_volt'] = parseFloat(parts[2]);
                return { type: 'autobal', data: result };
            }
            if (parts[0] === 'volt' && parts.length >= 3) {
                result[parts[1] + '_volt'] = parseFloat(parts[2]);
                return { type: 'autobal', data: result };
            }
            if (parts[0] === 'error') {
                return { type: 'autobal', data: { error: parts.slice(1).join(',') } };
            }
        }

        return { type: 'autobal', data: {} };
    }

    return { type: null, data: null };
}

module.exports = {
    hexToBytes,
    get16,
    get32,
    getS16,
    getS32,
    countBits,
    parseBMSRaw,
    parseJK01Settings,
    parseJK02CellInfo,
    parseTextMessage
};
