import {BluetoothLink} from './ble.js';
import {Client} from './protocol.js?v=demo4';
import {PreviewLink} from './preview.js';

const el = id => document.getElementById(id);
const label = (id, value) => { el(id).textContent = value; };
const fields = [
    ['開鎖端', 'lock', 'limit_open'], ['閉鎖端', 'lock', 'limit_closed'],
    ['減速馬達', 'lock', 'motor_running', '運轉', '停止'], ['伺服電源', 'lock', 'servo_powered', '開啟', '關閉'],
    ['擴大器', 'audio', 'amplifier', '開啟', '關閉'], ['電容觸控', 'touch', 'active'],
    ['傾倒開關', 'tilt', 'active', '傾倒', '正常'], ['警報', 'alarm', 'active', '鳴響', '靜音']
];
const readings = fields.map(([name]) => {
    const row = document.createElement('div');
    row.className = 'signal';
    const badge = document.createElement('span');
    row.append(name, badge);
    el('signals').append(row);
    return badge;
});

let current, ready = false, pendingAction = false, watchdog;
const phaseLabels = {
    locked: ['已上鎖', '鎖芯位於閉鎖端'],
    disengaging: ['退出卡榫', '伺服馬達動作中'],
    unlocking: ['開鎖中', '鎖芯正移往開鎖端'],
    unlocked: ['已開鎖', '鎖芯位於開鎖端'],
    locking: ['上鎖中', '鎖芯正移往閉鎖端'],
    engaging: ['卡榫定位', '伺服馬達動作中']
};

function log(type, payload) {
    const box = el('log');
    const pinned = box.scrollHeight - box.scrollTop - box.clientHeight < 30;
    const row = document.createElement('div');
    row.className = 'entry';
    const stamp = document.createElement('time');
    stamp.textContent = new Date().toTimeString().slice(0, 8);
    const tag = document.createElement('b');
    tag.textContent = type;
    tag.className = type;
    const message = document.createElement('span');
    message.textContent = typeof payload === 'string' ? payload : JSON.stringify(payload);
    row.append(stamp, tag, message);
    box.append(row);
    if (box.childElementCount > 150) box.firstChild.remove();
    if (pinned) box.scrollTop = box.scrollHeight;
}

function notice(message = '') {
    el('notice').hidden = !message;
    label('notice', message);
    if (message) log('ERR', message);
}

const soundHints = {
    ready:'由 ESP32 喇叭播放一次',
    playing:'正在輸出至 I²S',
    stopping:'正在停止音效',
    done:'I²S 輸出完成',
    missing:'讀不到 ding.mp3，請上傳 LittleFS 映像',
    decode_error:'MP3 解碼失敗或超過 3 秒',
    i2s_error:'I²S 輸出失敗，請檢查序列埠紀錄',
    unavailable:'音效初始化失敗，請檢查序列埠紀錄'
};

function buttons() {
    const preview = current?.link instanceof PreviewLink;
    const development = ready && current?.info?.ble.security_mode === 'development';
    const busy = !!current && !ready;
    el('connect').disabled = busy;
    el('connect').querySelector('span').textContent = ready && !preview ? '中斷連線' : '連接裝置';
    el('preview').hidden = !!current && !preview;
    el('preview').disabled = busy;
    el('preview').querySelector('span').textContent = preview ? '結束預覽' : '離線預覽';
    for (const id of ['ping','json','sendBtn']) el(id).disabled = !ready;
    el('refreshBtn').disabled = !development;
    const bench = isBench();
    const d = current?.demo;
    const servo = bench && isServo(current.info.firmware_version);
    const features = servo && current.info.firmware_version === 'feature-debug-1';
    el('featureNav').hidden = !features;
    el('touchConfig').hidden = el('latchConfig').hidden = !features;
    if (features) featureControls(d);
    el('servoPanel').hidden = !servo;
    el('motorPanel').hidden = servo;
    document.querySelector('.lock-actions').hidden = servo;
    el('touchPanel').hidden = !servo || (features && current.latchPage);
    if (servo) {
        const compatible = features || current.info.firmware_version === 'servo-demo-3';
        label('touchRaw', !compatible ? '需更新至 servo-demo-3' : !d ? '讀取中…' :
            Number.isInteger(d.touch_raw) && d.touch_raw >= 0 ? String(d.touch_raw) : '無法讀取');
        servoControls(d);
    } else {
        label('touchRaw', '—');
    }
    const canMove = bench && d?.enabled && !d.motor && !d.checking && !d.fault && !current?.acting;
    document.body.toggleAttribute('data-bench', bench);
    el('demoPanel').hidden = !bench || (features && !current.latchPage);
    el('deviceInfo').hidden = bench;
    el('stopBtn').hidden = !bench;
    const playing = d?.audio === 'playing' || d?.audio === 'stopping';
    const loading = current?.acting?.cmd === 'demo_sound';
    const tone = current?.audioCmd === 'demo_tone';
    const blocked = !bench || !d || d.enabled || !!current?.acting;
    el('soundBtn').disabled = blocked || !['ready','done','decode_error','i2s_error'].includes(d?.audio);
    el('toneBtn').hidden = current?.info?.firmware_version !== 'n20-demo-5';
    el('toneBtn').disabled = blocked || !['ready','done','missing','decode_error','i2s_error'].includes(d?.audio);
    el('soundBtn').querySelector('span').textContent = loading ? '傳送中…' : playing && !tone ? '播放中…' : '播放音效';
    el('toneBtn').querySelector('span').textContent = playing && tone ? '播放中…' : '1 kHz 測試音';
    label('soundSource', tone ? '1 kHz · 單聲道 · 1 秒' : 'ding.mp3 · 單聲道');
    const soundHint = !d ? '正在讀取音效狀態…' : !d.audio ? '請更新至 n20-demo-4 韌體' :
        d.enabled ? '請先按「立即停止」退出馬達控制' : soundHints[d.audio] || '音效無法使用';
    if (el('soundHint').textContent !== soundHint) label('soundHint', soundHint);
    const ledAvailable = typeof d?.warning_led === 'boolean';
    el('ledBtn').disabled = !bench || !ledAvailable || !d.enabled || !!current?.acting;
    el('ledBtn').setAttribute('aria-pressed', String(!!d?.warning_led));
    el('ledBtn').querySelector('span').textContent = d?.warning_led ? '關閉警示 LED' : '開啟警示 LED';
    const ledHint = !d ? '' : !ledAvailable ? '請更新至 n20-demo-4 韌體' :
        d.warning_led ? '已開啟，10 秒後自動熄滅' : '已關閉，每次點亮 10 秒';
    if (el('ledHint').textContent !== ledHint) label('ledHint', ledHint);
    const legacy = bench && ['n20-demo-1','n20-demo-2'].includes(current.info.firmware_version);
    const enabling = current?.acting?.cmd === 'demo_enable';
    const title = enabling ? '啟用中…' : '啟用實體控制';
    if (el('enableBtn').textContent !== title) label('enableBtn', title);
    const side = el('startSide').value;
    const hint = legacy ? '請先燒錄 n20-demo-4 韌體' :
        !d ? '正在讀取端點狀態…' : enabling ? '等待 ESP32 回覆…' :
        current.enableError || (d.limit_open && d.limit_closed ? '兩端同時觸發，請檢查按鈕。' :
        !side ? '請先目視確認並選擇齒條目前所在端。' :
        '啟用時馬達不會轉動。');
    if (el('enableHint').textContent !== hint) label('enableHint', hint);
    el('demoForm').hidden = !!d?.enabled;
    el('enabledNote').hidden = !d?.enabled;
    el('enableBtn').disabled = legacy || !d || !side || playing || !!current?.acting;
    el('startSide').disabled = enabling;
    el('refreshBtn').hidden = bench;
    const simulated = development && !pendingAction && !current.state.missing;
    const phase = current?.state.data?.lock?.state;
    el('unlockBtn').disabled = bench ? !canMove || d.side !== 'closed' : !simulated || phase !== 'locked';
    el('lockBtn').disabled = bench ? !canMove || d.side !== 'open' :
        !simulated || !current.info.simulate_lock || phase !== 'unlocked';
    el('unlockBtn').querySelector('span').textContent = development ? '模擬開鎖' : '開鎖';
    el('lockBtn').querySelector('span').textContent = development ? '模擬上鎖' : '上鎖';
    label('lockLabel', servo ? 'SG90 指令角度' : bench ? '齒條位置' : '鎖具狀態');
}

function render(state) {
    const data = state?.data;
    const phase = data?.lock?.state;
    const [title, hint] = phaseLabels[phase] ?? ['等待連線','連接 BK_ESP 或使用離線預覽'];
    document.body.dataset.phase = phase || '';
    label('lockState', title);
    label('hint', hint);
    label('revision', 'REV ' + (state?.rev ?? '—'));
    label('percent', data?.battery?.percent ?? '—');
    label('voltage', data?.battery ? (data.battery.voltage_mv / 1000).toFixed(2) + ' V' : '— V');
    el('charge').style.width = (data?.battery?.percent ?? 0) + '%';
    label('grade', ({normal:'正常',low:'偏低',critical:'極低',emergency:'緊急'})[data?.battery?.state] ?? '—');
    label('power', ({locked:'省電待機',active:'運作中',emergency:'緊急供電'})[data?.power?.mode] ?? '—');
    label('keyless', data?.keyless?.state === 'disabled' ? '停用' : data?.keyless?.state ?? '—');
    fields.forEach(([, section, key, active = '觸發', idle = '未觸發'], i) => {
        const value = data?.[section]?.[key];
        readings[i].className = value ? 'reading on' : 'reading';
        readings[i].textContent = value == null ? '—' : value ? active : idle;
    });
    el('faults').hidden = !data?.errors?.length;
    label('faults', data?.errors?.join('、') || '');
    buttons();
}

function disconnected(reason) {
    const stale = !!current?.state.data;
    clearTimeout(current?.poll);
    el('isolated').checked = false;
    el('degrees').value = 90;
    label('travel', '');
    label('markOut', '記錄退出');
    label('markIn', '記錄卡入');
    el('demoForm').reset();
    current = null;
    ready = pendingAction = false;
    clearTimeout(watchdog);
    render(null);
    el('mode').hidden = true;
    el('connection').classList.remove('live');
    label('connection', '未連線');
    for (const field of ['auth','version','encrypted','bonded']) label(field, '—');
    label('rtt', '');
    if (stale) label('hint', '資料已過期，請重新連線');
    log('SYS', reason);
    if (!['已中斷連線','已結束預覽'].includes(reason)) notice(reason);
}

async function connect(preview) {
    notice();
    if (current) {
        const wasPreview = current.link instanceof PreviewLink;
        current.close(wasPreview ? '已結束預覽' : '已中斷連線');
        if (preview || !wasPreview) return;
    }
    const client = new Client(preview ? new PreviewLink() : new BluetoothLink(), {
        log, state:render, closed:disconnected,
        event:msg => {
            if (['unlock_completed','lock_completed'].includes(msg.event) && msg.simulated === true) {
                pendingAction = false;
                clearTimeout(watchdog);
                if (client.state.data?.lock?.state !== (msg.event === 'lock_completed' ? 'locked' : 'unlocked')) run({cmd:'get_state'});
                buttons();
            }
        }
    });
    current = client;
    buttons();
    label('connection', '連線中');
    try {
        await client.connect();
        if (current !== client) return;
        ready = true;
        const {ble, firmware_version} = client.info;
        const dev = ble.security_mode === 'development';
        label('connection', preview ? '預覽中' : '已連線');
        el('connection').classList.add('live');
        label('mode', preview ? '離線預覽・模擬資料' : dev ? '開發模式・模擬資料' :
            ble.security_mode === 'owner' ? '正式模式・僅供查詢' : '未知模式');
        el('mode').hidden = false;
        label('version', firmware_version);
        label('auth', ble.authenticated ? '已驗證' : '未驗證');
        label('encrypted', preview ? '不適用' : ble.encrypted ? '已加密' : '未加密');
        label('bonded', preview ? '不適用' : ble.bonded ? '已綁定' : '未綁定');
        if (isBench()) {
            label('mode', '實體展示・測試台');
            label('lockState', '等待確認');
            label('hint', isServo(firmware_version) ? '正在讀取伺服狀態…' : '連線成功，請確認起點');
            pollDemo(client);
        } else if (!dev) {
            label('lockState', '無控制權限');
            label('hint', '此版本僅提供連線測試與裝置資訊');
        }
        log('SYS', preview ? '離線預覽，未使用藍牙' : '已連接 ' + client.name);
        buttons();
    } catch (err) {
        client.close(err.name === 'NotFoundError' ? '未選取藍牙裝置' : err.message);
    }
}

async function run(command) {
    const client = current;
    if (!ready) return;
    notice();
    const action = ['unlock','simulate_lock'].includes(command?.cmd);
    if (action && (pendingAction || client.state.missing)) return;
    if (action) { pendingAction = true; buttons(); }
    try {
        const start = performance.now();
        const reply = await client.request(command);
        if (current !== client) return;
        if (command.cmd === 'ping') label('rtt', Math.round(performance.now() - start) + ' ms');
        if (action && pendingAction && reply.status === 'accepted') {
            watchdog = setTimeout(() => {
                pendingAction = false;
                run({cmd:'get_state'});
                notice('未收到完成事件，正在重新取得狀態');
            }, 6000);
        }
    } catch (err) {
        if (current !== client) return;
        if (action) pendingAction = false;
        notice(err.message);
    } finally { buttons(); }
}

el('connect').onclick = () => connect(false);
el('preview').onclick = () => connect(true);
el('ping').onclick = () => run({cmd:'ping'});
el('refreshBtn').onclick = () => run({cmd:'get_state'});
function isServo(version) {
    return ['servo-demo-1','servo-demo-2','servo-demo-3','feature-debug-1'].includes(version);
}

function isBench() {
    return ready && current?.info?.ble.security_mode === 'bench';
}

const demoErrors = {
    both_limits:'兩端同時觸發', unexpected_limit:'靜止時出現非預期端點',
    wrong_endpoint:'碰到相反端點', release_timeout:'起點未正常釋放',
    travel_timeout:'3.5 秒內未到達目標', unstable_target:'端點不穩定',
    short_pulse:'端點訊號過短', session_expired:'展示逾時或通訊中斷'
};

function showDemo(client, d) {
    if (current !== client) return;
    if (client.demo?.enabled && !d.enabled) el('demoForm').reset();
    client.demo = d;
    const phase = d.motor > 0 ? 'locking' : d.motor < 0 ? 'unlocking' :
        d.checking ? 'engaging' : d.side === 'open' ? 'unlocked' : d.side === 'closed' ? 'locked' : '';
    render({data:{lock:{state:phase,limit_open:d.limit_open,limit_closed:d.limit_closed,
        motor_running:!!d.motor},errors:d.fault ? [demoErrors[d.fault] || d.fault] : []}});
    readings[3].textContent = '未控制';
    if (isServo(client.info.firmware_version)) {
        label('revision', 'SG90 · BLE');
        readings[3].textContent = '無回授';
        label('lockState', d.fault ? '已停機' : d.angle ? d.angle + '°' : '尚未試轉');
        label('hint', d.pwm ? 'PWM 輸出中' : 'PWM 已停止，實際位置請目視確認');
        return;
    }
    label('revision','N20 · BLE');
    label('lockState', d.fault ? '已停機' : !d.enabled ? '等待確認' : d.checking ? '確認端點' :
        d.motor > 0 ? '上鎖中' : d.motor < 0 ? '開鎖中' : d.side === 'open' ? '開鎖端' : '閉鎖端');
    label('hint', d.fault ? '請排除異常後重新確認起點' : !d.enabled ?
        (d.audio ? '馬達未啟用，試播音效不需選擇起點' : '請確認起點並啟用實體控制') :
        d.motor ? '觸底即停，最長 3.5 秒' : '卡榫未連動，請目視確認位置');
}

async function pollDemo(client) {
    if (client !== current || !isBench()) return;
    try {
        if (!client.acting) showDemo(client, (await client.request({cmd:'demo_state'})).data);
    } catch (err) {
        if (client === current) client.close(err.message);
        return;
    }
    if (client === current) client.poll = setTimeout(() => pollDemo(client), 180);
}

async function demoAction(cmd, topic) {
    const client = current;
    if (!isBench() || (client.acting && cmd !== 'demo_stop')) return;
    const action = {cmd, topic};
    if (cmd === 'demo_sound' || cmd === 'demo_tone') client.audioCmd = cmd;
    client.enableError = '';
    if (cmd === 'demo_stop' || cmd === 'demo_servo') client.tested = null;
    client.acting = action;
    buttons();
    notice();
    try {
        const reply = await client.request(action);
        if (client === current && client.acting === action) {
            if (cmd === 'demo_servo' && reply.data.pwm) client.tested = Number(topic);
            showDemo(client, reply.data);
        }
    } catch (err) {
        if (current === client && client.acting === action) {
            if (cmd === 'demo_enable') client.enableError = '無法啟用，' + err.message;
            notice(err.message);
        }
    } finally {
        if (current === client && client.acting === action) {
            client.acting = null;
            buttons();
        }
    }
}
const steps = document.querySelectorAll('[data-step]');
function servoControls(d) {
    const hold = current.info.firmware_version !== 'servo-demo-1';
    label('servoMode', hold ? '45–135° · 按試轉後持續保持角度，按「立即停止」解除 PWM。' :
        '45–135° · 舊版韌體每次輸出 600 ms。');
    const angle = el('degrees').valueAsNumber;
    label('target', angle + '°');
    for (const btn of steps) {
        const next = angle + Number(btn.dataset.step);
        btn.disabled = next < 45 || next > 135;
    }
    const hint = !d ? '正在讀取狀態…' : d.fault ? '請斷電排除故障後重啟裝置' :
        d.limit_open || d.limit_closed ? '請先確認兩端按鈕都已放開' :
        current.acting ? '等待回覆…' :
        d.pwm ? (hold ? '持續輸出 PWM，可重新試轉或記錄目前指令角度。' : '輸出中…') :
        !el('isolated').checked ? '請先確認測試台已隔離' :
        d.latch_cfg ? '目視確認後可記錄指令角度，按「儲存卡榫設定」寫入裝置。' :
        '目視確認後，可記錄上次指令角度。斷線後清除。';
    if (el('servoHint').textContent !== hint) label('servoHint', hint);
    const blocked = !d || d.latch_cfg?.[0] === 0 || typeof d.pwm !== 'boolean' || (!hold && d.pwm) || d.fault || d.limit_open || d.limit_closed ||
        current.acting || !el('isolated').checked;
    el('tryServo').disabled = !!blocked;
    label('tryServo', '試轉至 ' + angle + '°');
    el('markOut').disabled = el('markIn').disabled = !!blocked || !d.angle || d.angle !== current.tested;
}
el('degrees').oninput = buttons;
el('isolated').onchange = () => {
    if (!el('isolated').checked) demoAction('demo_stop');
    buttons();
};
for (const btn of steps) btn.onclick = () => {
    const delta = Number(btn.dataset.step);
    el('degrees').value = delta ? el('degrees').valueAsNumber + delta : 90;
    buttons();
};
el('tryServo').onclick = () => demoAction('demo_servo', el('degrees').value);
for (const [key, name] of [['markOut','退出'], ['markIn','卡入']]) {
    el(key).onclick = () => {
        current[key] = current.demo.angle;
        if (current.demo.latch_cfg) el(key === 'markIn' ? 'engageDeg' : 'releaseDeg').value = current[key];
        label(key, name + ' ' + current[key] + '°');
        if (current.markIn && current.markOut) {
            const delta = current.markIn - current.markOut;
            label('travel', '退出 → 卡入需轉 ' + Math.abs(delta) + '°' +
                (delta ? (delta > 0 ? '（增加角度）' : '（減少角度）') : ''));
        }
    };
}
el('startSide').onchange = () => {
    if (!isBench()) return;
    current.enableError = '';
    notice();
    buttons();
};
el('demoForm').onsubmit = event => {
    event.preventDefault();
    demoAction('demo_enable', el('startSide').value);
};
el('stopBtn').onclick = () => demoAction('demo_stop');

const featureForms = [
    ['touch', 'touchEnabled', 'dropPct', 'lightSec'],
    ['latch', 'latchEnabled', 'engageDeg', 'releaseDeg']
];
function featureControls(d) {
    el('selectIn').disabled = el('selectOut').disabled = !d?.latch_cfg;
    el('touchTab').disabled = !current.latchPage || !!d?.pwm || !!current.acting;
    el('latchTab').disabled = !!current.latchPage;
    for (const [key, toggle, first, second] of featureForms) {
        const config = d?.[key + '_cfg'];
        el(key + 'Config').querySelector('button').disabled = !config || !!d.pwm || !!current.acting;
        if (!config) continue;
        const signature = config.join('_');
        if (current[key + 'Saved'] !== signature) {
            current[key + 'Saved'] = signature;
            el(toggle).checked = !!config[0];
            el(first).value = config[1];
            el(second).value = config[2];
        }
    }
    if (!d?.touch_cfg) return;
    label('touchStatus', (d.touch_cfg[0] ? '已啟用' : '已停用') +
        ' · 基準 ' + (d.baseline || '—') + (d.touch_active ? ' · 觸碰中' : ' · 未觸碰') +
        (d.warning_led ? ' · D13 亮' : ' · D13 滅'));
    label('latchStatus', (d.latch_cfg[0] ? '已啟用' : '已停用') +
        ' · 已存卡入 ' + d.latch_cfg[1] + '°、退出 ' + d.latch_cfg[2] + '°。停止 PWM 後可儲存。');
}
for (const [id, index] of [['selectIn', 1], ['selectOut', 2]]) {
    el(id).onclick = () => {
        el('degrees').value = current.demo.latch_cfg[index];
        buttons();
    };
}
for (const [key, toggle, first, second] of featureForms) {
    el(key + 'Config').onsubmit = event => {
        event.preventDefault();
        demoAction('set_' + key, [Number(el(toggle).checked), el(first).valueAsNumber,
            el(second).valueAsNumber].join('_'));
    };
    el(key + 'Tab').onclick = () => {
        current.latchPage = key === 'latch';
        buttons();
    };
}
el('soundBtn').onclick = () => demoAction('demo_sound');
el('toneBtn').onclick = () => demoAction('demo_tone');
el('ledBtn').onclick = () => demoAction(current.demo.warning_led ? 'demo_led_off' : 'demo_led_on');
el('unlockBtn').onclick = () => isBench() ? demoAction('demo_reverse') : run({cmd:'unlock'});
el('lockBtn').onclick = () => isBench() ? demoAction('demo_forward') : run({cmd:'simulate_lock'});
document.addEventListener('visibilitychange', () => {
    if (document.hidden && isBench()) current.close('展示頁已隱藏，控制已中斷');
});
el('clear').onclick = () => el('log').replaceChildren();
el('command').onsubmit = event => {
    event.preventDefault();
    try { run(JSON.parse(el('json').value.trim() || el('json').placeholder)); }
    catch { notice('JSON 格式錯誤，請檢查引號與括號'); }
};
render(null);
log('SYS', '等待連線。送出 JSON 指令時會自動加入 id。');
