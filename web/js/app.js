import {BluetoothLink} from './ble.js';
import {Client, errorText} from './protocol.js';
import {fetchLogWindow} from './log_reader.js';

const el = id => document.getElementById(id);
const show = (id, value) => { el(id).textContent = value ?? '—'; };
const configurations = [
    ['touch', 'touchEnabled', 'drop', 'seconds'],
    ['latch', 'latchEnabled', 'engage', 'release']
];
const LOG_DEFAULT_PAGE_SIZE = 30;
let client, state, pending, pollTimer, tested, logOffset = 0, logSnapshot;
const faultLabels = {both_limits:'兩端同時觸發', unexpected_limit:'端點異常', session_expired:'心跳逾時'};

function mechanismStatus(s) {
    if (!s) return '等待裝置回報';
    if (s.fault || (s.limit_open && s.limit_closed)) return '故障停機';
    if (s.phase === 'unknown') return '鎖芯位置未知';
    if (s.phase === 'closed') return '已到閉鎖端，卡榫未確認';
    if (s.phase === 'unlocked') return '已開鎖';
    if (s.phase === 'locked') return '上鎖流程完成';
    if (s.phase && s.phase !== 'idle') return '機構動作中';
    if (s.pwm) return '卡榫校正中';
    if (s.limit_open) return '開鎖端觸發';
    if (s.limit_closed) return '閉鎖端觸發，卡榫位置未確認';
    return '待命，鎖芯位置未知';
}

function display(next) {
    const previous = state;
    state = next;
    show('travel', next && ({unknown:'鎖芯位置未知',closed:'已到閉鎖端，卡榫未確認',unlocked:'已開鎖',idle:mechanismStatus(next),closing:'鎖芯閉合中',check_closed:'複查閉鎖端',engage:'卡榫卡入中',locked:'上鎖流程完成',release:'卡榫退出中',release_to_close:'關鎖前退出卡榫',opening:'鎖芯開啟中',check_open:'複查開鎖端'}[next.phase]));
    const powerMode = next?.power_mode === 1 ? 'Modem Sleep' : '一般';
    const powerStatus = next?.power_mode === 1
        ? next.power_policy_active ? '待機省電中' : '連線期間暫停'
        : '常態運作';
    show('batteryReading', next && `ADC ${next.adc ?? '—'} ／ ${next.mv || '—'} mV ／ ${next.pct >= 0 ? next.pct + '%' : '待校準'} ／ ${powerMode}（${powerStatus}）`);
    if (next?.power_mode !== previous?.power_mode)
        el('powerMode').value = String(next?.power_mode ?? 0);
    if (next?.battery_threshold !== previous?.battery_threshold)
        el('batteryThreshold').value = next?.battery_threshold ?? '';
    if (next?.travel_timeout !== previous?.travel_timeout)
        el('travelTimeout').value = next?.travel_timeout ?? '';
    if (next?.startup_behavior !== previous?.startup_behavior)
        el('startupBehavior').value = String(next?.startup_behavior ?? 1);
    if (next?.volume !== previous?.volume) el('volume').value = next?.volume ?? '';
    if (next?.tilt_volume !== previous?.tilt_volume) el('tiltVolume').value = next?.tilt_volume ?? '';
    if (next?.keyless_enabled !== previous?.keyless_enabled)
        el('autoUnlock').checked = !!next?.keyless_enabled;
    if (next?.auto_lock_enabled !== previous?.auto_lock_enabled)
        el('autoLock').checked = !!next?.auto_lock_enabled;
    show('mechanism', mechanismStatus(next));
    for (const [key, toggle, a, b] of configurations) {
        const values = next?.[key + '_cfg'];
        if (!values || values.join() !== previous?.[key + '_cfg']?.join()) {
            el(toggle).checked = !!values?.[0];
            el(a).value = values?.[1] ?? '';
            el(b).value = values?.[2] ?? '';
        }
    }
    show('raw', next ? next.touch_raw ?? '讀取失敗' : null);
    show('baseline', next?.baseline || null);
    show('active', next && (!next.touch_cfg[0] ? '已停用' : !next.touch_raw ? '無讀值' : next.touch_active ? '觸碰中' : '已放開'));
    show('light', next && (next.warning_led ? '亮' : '滅'));
    show('tilt', !next ? '等待裝置回報' :
        typeof next.tilt === 'boolean' ? (next.tilt ? '傾倒' : '未傾倒') : '韌體未回報');
    show('angle', next?.angle ? next.angle + '°' : null);
    show('pwm', next && (next.pwm ? '保持中' : '停止'));
    show('openLimit', next && (next.limit_open ? '觸發' : '放開'));
    show('closedLimit', next && (next.limit_closed ? '觸發' : '放開'));
    show('fault', next?.fault ? (faultLabels[next.fault] || next.fault) + '，請斷電排除故障後重啟。' : '');
    show('keylessStatus', !next ? '等待裝置回報' :
        ({disabled:'已停用',wait_leave:'等待擁有者離開',armed:'已確認離開，等待返回'})[next.keyless_state] ||
        '狀態未回報');
    show('autoLockStatus', !next ? '等待裝置回報' :
        next.auto_lock_enabled ? '已啟用，將依連續無 BLE 連線時間計時' : '已停用');
    controls();
}

function controls() {
    const busy = !state || !!pending;
    for (const [key] of configurations) el(key + 'Form').elements[0].disabled = busy || state.pwm;
    for (const id of ['arm','unlock','upload','refreshFiles','saveHorn','saveTilt','testHorn','testTilt',
        'hornFile','tiltFile','gain','saveTiltVolume','calibrate','saveBatteryThreshold','powerMode','savePowerMode',
        'logEnabled','logPageSize','saveLogSetting','refreshLogs','clearLogs','newerLogs','olderLogs',
        'autoUnlock','autoLock','travelTimeout','saveTravelTimeout','startupBehavior','saveStartupBehavior'])
        el(id).disabled = busy || state.pwm;
    el('bindOwner').disabled = !client || !!client.link.ownerStatus?.bound || !!pending;
    el('unbindOwner').disabled = !client || !client.link.ownerStatus?.owner || !!pending;
    el('autoUnlock').disabled = busy || !!state?.pwm || !client?.link.authorized;
    el('autoLock').disabled = busy || !!state?.pwm || !client?.link.authorized;
    el('newerLogs').disabled = busy || state.pwm || logOffset === 0;
    el('olderLogs').disabled = busy || state.pwm ||
        !logSnapshot || logOffset + logSnapshot.entries.length >= logSnapshot.count;
    el('arm').disabled = el('unlock').disabled = busy;
    const supportsClose = client?.info?.close_enabled;
    show('closeSupport', !state ? '等待裝置連線' : supportsClose === false ? '此韌體支援開鎖與停止，關鎖未啟用。' :
        supportsClose === true ? '此韌體支援開鎖、關鎖與停止。' : '此韌體未回報關鎖能力，操作結果以裝置回覆為準。');
    el('halt').disabled = !state;
    el('restart').disabled = busy || !!state?.pwm;
    for (const button of document.querySelectorAll('[data-page]')) {
        const inTravel = state && !['idle','unknown','closed','locked','unlocked'].includes(state.phase);
        button.disabled = !!pending || (inTravel && button.dataset.page !== 'core') ||
            (!!state?.pwm && !inTravel && button.dataset.page !== 'latch');
    }
    const canTest = !busy && state.latch_cfg[0] && !state.fault && !state.limit_open && !state.limit_closed;
    el('isolated').disabled = !state;
    el('target').disabled = el('useIn').disabled = el('useOut').disabled = busy;
    el('try').disabled = !canTest || !el('isolated').checked;
    el('markIn').disabled = el('markOut').disabled = !canTest || !el('isolated').checked || !tested || tested !== state.angle;
    el('stop').disabled = !state;

}

function reset(reason) {
    clearTimeout(pollTimer);
    client = pending = tested = null;
    el('audioFiles').replaceChildren();
    el('hornFile').replaceChildren();
    el('tiltFile').replaceChildren();
    el('eventLogs').replaceChildren();
    el('autoUnlock').checked = false;
    el('autoLock').checked = false;
    el('logEnabled').checked = false;
    logOffset = 0;
    logSnapshot = null;
    show('logSummary', '尚未讀取紀錄');
    el('target').value = 90;
    el('isolated').checked = false;
    show('connection', '未連線');
    show('connect', '掃描並連接');
    el('connect').disabled = false;
    el('restart').disabled = true;
    for (const key of ['name','version','security']) show(key, null);
    show('ownerStatus', '尚未連線');
    show('message', reason);
    display(null);
}

async function poll(link) {
    if (link !== client) return;
    try {
        if (!pending) {
            const reply = await link.request({cmd:'demo_state'});
            if (client === link) display(reply.data);
        }
        if (client === link) pollTimer = setTimeout(() => poll(link), 180);
    } catch (err) { link.close(`讀取裝置狀態失敗（${errorText(err)}）`); }
}

el('connect').onclick = async () => {
    if (client) return client.close();
    let phase = '檢查 Web Bluetooth';
    const link = new Client(new BluetoothLink(), reason => {
        if (client === link) reset(reason);
    }, stage => {
        phase = stage;
        if (client === link) show('connection', stage);
    });
    client = link;
    el('connect').disabled = true;
    show('message', '');
    show('connection', '連線中');
    try {
        await link.connect();
        if (client !== link) return;
        show('ownerStatus', link.link.ownerStatus.bound
            ? '已綁定此擁有者設備'
            : '尚未綁定；請按「綁定此設備」並完成系統配對');
        if (!link.link.authorized) {
            show('name', link.name);
            show('connection', '已連線，尚未綁定（requestDevice 掃描選取）');
            show('connect', '中斷連線');
            el('connect').disabled = false;
            controls();
            return;
        }
        if (link.info?.firmware_version !== 'feature-debug-1' || link.info.ble?.security_mode !== 'owner')
            throw Error('此頁需要 feature-debug-1，目前裝置版本為 ' + (link.info?.firmware_version ?? '未知'));
        show('name', link.name);
        show('version', link.info.firmware_version);
        show('security', link.info.ble.encrypted && link.info.ble.bonded ? '擁有者已配對並加密' : '未完成擁有者配對');
        show('connection', '已連線（requestDevice 掃描選取）');
        show('connect', '中斷連線');
        el('connect').disabled = false;
        poll(link);
    } catch (err) {
        const cancelled = !link.link.device && err?.name === 'NotFoundError';
        link.close(cancelled ? '未選取裝置或找不到符合條件的裝置，請重新掃描。'
            : `${phase} 失敗（${errorText(err)}）`);
    }
};

async function action(cmd, topic, feedback) {
    const link = client;
    if (!state || !link?.link.authorized || (pending && cmd !== 'demo_stop')) return false;
    const request = {cmd, topic};
    pending = request;
    if (cmd === 'demo_servo' || cmd === 'demo_stop') tested = null;
    controls();
    show('message', '');
    try {
        const reply = await link.request(request);
        if (client !== link || pending !== request) return;
        if (cmd === 'demo_servo' && reply.data.pwm) tested = reply.data.angle;
        display(reply.data);
        show('message', feedback);
        return true;
    } catch (err) {
        if (client === link && pending === request) show('message', err.message);
        return false;
    } finally {
        if (pending === request) { pending = null; controls(); }
    }
}

for (const [key, toggle, first, second] of configurations) {
    el(key + 'Form').onsubmit = event => {
        event.preventDefault();
        const topic = [Number(el(toggle).checked), el(first).valueAsNumber, el(second).valueAsNumber].join('_');
        action('set_' + key, topic, '設定已儲存至裝置');
    };
}

el('bindOwner').onclick = async () => {
    const link = client;
    if (!link || pending || link.link.ownerStatus?.bound) return;
    const job = {};
    pending = job;
    controls();
    show('message', '請在作業系統配對提示中確認此設備…');
    try {
        await link.link.bindOwner();
        if (client !== link || pending !== job) return;
        link.info = (await link.request({cmd:'get_info'})).data;
        show('ownerStatus', '此設備已綁定為擁有者');
        show('security', link.info.ble.encrypted && link.info.ble.bonded ? '擁有者已配對並加密' : '未完成擁有者配對');
        display((await link.request({cmd:'demo_state'})).data);
        poll(link);
        show('message', '綁定完成');
    } catch (error) {
        if (client === link) show('message', error.message);
    } finally {
        if (pending === job) { pending = null; controls(); }
    }
};

el('unbindOwner').onclick = async () => {
    const link = client;
    if (!link || pending || !link.link.ownerStatus?.owner) return;
    if (!confirm('取消此設備的擁有者綁定？自動開鎖也會停用。')) return;
    const job = {};
    pending = job;
    controls();
    try {
        await link.link.unbindOwner();
        show('message', '已取消綁定並中斷連線。若要重新綁定此手機，請先在手機藍牙設定中移除 BK_ESP，再重新連線配對。');
        setTimeout(() => { if (client === link) link.close('擁有者綁定已取消'); }, 250);
    } catch (error) {
        if (client === link) show('message', error.message);
    } finally {
        if (pending === job) { pending = null; controls(); }
    }
};

el('autoUnlock').onchange = async () => {
    const enabled = el('autoUnlock').checked;
    if (!await action('set_keyless', enabled ? '1' : '0',
        enabled ? '已啟用離開後返回自動開鎖' : '已停用自動開鎖'))
        el('autoUnlock').checked = !enabled;
};
el('autoLock').onchange = async () => {
    const enabled = el('autoLock').checked;
    if (!await action('set_auto_lock', enabled ? '1' : '0',
        enabled ? '已啟用 30 分鐘無 BLE 連線自動上鎖' : '已停用無連線自動上鎖'))
        el('autoLock').checked = !enabled;
};
for (const button of document.querySelectorAll('[data-page]')) {
    button.onclick = () => {
        for (const option of document.querySelectorAll('[data-page]')) {
            const selected = option === button;
            el(option.dataset.page).hidden = !selected;
            if (selected) option.setAttribute('aria-current', 'page');
            else option.removeAttribute('aria-current');
        }
        show('message', '');
        if (button.dataset.page === 'speaker' && client) refreshAudioFiles();
        if (button.dataset.page === 'logs' && client) refreshLogs();
    };
}
el('useIn').onclick = () => { el('target').value = state.latch_cfg[1]; };
el('useOut').onclick = () => { el('target').value = state.latch_cfg[2]; };
el('try').onclick = () => {
    if (el('target').reportValidity()) action('demo_servo', String(el('target').valueAsNumber), '試轉中，請目視確認卡榫角度。');
};
for (const [id, field] of [['markIn','engage'], ['markOut','release']]) {
    el(id).onclick = () => {
        el(field).value = tested;
        show('message', '已填入 ' + tested + '°，請停止 PWM 後儲存卡榫設定。');
    };
}
el('stop').onclick = () => action('demo_stop', undefined, 'PWM 已停止');
el('isolated').onchange = () => {
    if (!el('isolated').checked && (state?.pwm || pending)) el('stop').click();
    controls();
};
document.addEventListener('visibilitychange', () => {
    if (document.hidden && state) client?.close('頁面已隱藏，測試台連線已中斷');
});
reset('');

el('arm').onclick = () => action('bench_close', undefined, '已請求關鎖');
el('unlock').onclick = () => action('bench_unlock', undefined, '已請求開鎖');
el('halt').onclick = () => action('demo_stop', undefined, '已停止鎖芯動作');
el('restart').onclick = () => action('restart', undefined, '裝置已接收重新啟動指令');
el('gain').onclick = () => el('volume').reportValidity() && action('set_volume', el('volume').value, '已儲存音量');
el('saveTiltVolume').onclick = () => el('tiltVolume').reportValidity() &&
    action('set_tilt_volume', el('tiltVolume').value, '已儲存傾倒警報音量');
el('calibrate').onclick = () => action('set_battery', ['reference','empty','full'].map(id => el(id).value).join('_'), '已儲存校準');
el('saveBatteryThreshold').onclick = () => el('batteryThreshold').reportValidity() &&
    action('set_battery_threshold', el('batteryThreshold').value, '已儲存低電門檻');
el('saveTravelTimeout').onclick = () => el('travelTimeout').reportValidity() &&
    action('set_travel_timeout', el('travelTimeout').value, '已儲存鎖芯行程逾時');
el('saveStartupBehavior').onclick = () =>
    action('set_startup_behavior', el('startupBehavior').value,
        el('startupBehavior').value === '1'
            ? '已儲存：開機預設執行關閉'
            : '已儲存：開機預設執行開鎖');
el('savePowerMode').onclick = () =>
    action('set_power_mode', el('powerMode').value, '已儲存待機模式');

function renderAudioFiles(catalog) {
    if (!Array.isArray(catalog.files) || typeof catalog.speaker !== 'string' || typeof catalog.tilt !== 'string')
        throw Error('裝置回傳的 LittleFS 音檔清單格式錯誤');
    const files = [...catalog.files].sort();
    for (const [id, selected] of [['hornFile', catalog.speaker], ['tiltFile', catalog.tilt]]) {
        const select = el(id);
        select.replaceChildren();
        for (const name of files) {
            const option = document.createElement('option');
            option.value = name;
            option.textContent = name + '.pcm';
            select.append(option);
        }
        select.value = selected;
    }
    const list = el('audioFiles');
    list.replaceChildren();
    for (const name of files) {
        const item = document.createElement('li');
        const label = document.createElement('span');
        label.textContent = name + '.pcm';
        const remove = document.createElement('button');
        remove.textContent = '刪除';
        remove.disabled = name === 'ding' || name === catalog.speaker || name === catalog.tilt;
        remove.onclick = () => {
            if (confirm(`刪除 LittleFS 音檔 ${name}.pcm？`))
                requestAudioCommand('audio_delete', name, '音檔已刪除');
        };
        item.append(label, remove);
        list.append(item);
    }
}

async function refreshAudioFiles() {
    const link = client;
    if (!link || !state || pending) return;
    const job = {};
    pending = job;
    controls();
    try {
        const reply = await link.request({cmd:'audio_list'});
        if (client === link && pending === job) renderAudioFiles(reply.data);
    } catch (error) {
        if (client === link && pending === job) show('message', error.message);
    } finally {
        if (pending === job) { pending = null; controls(); }
    }
}

async function requestAudioCommand(cmd, topic, feedback) {
    const link = client;
    if (!link || !state || pending) return;
    const job = {};
    pending = job;
    controls();
    show('message', '');
    try {
        const reply = await link.request({cmd, topic});
        if (client !== link || pending !== job) return;
        renderAudioFiles(reply.data);
        show('message', feedback);
    } catch (error) {
        if (client === link && pending === job) show('message', error.message);
    } finally {
        if (pending === job) { pending = null; controls(); }
    }
}

const logEventLabels = {
    1:'韌體啟動', 2:'BLE 已連線', 3:'BLE 已中斷', 4:'鎖具請求', 5:'鎖芯流程狀態',
    6:'N20 馬達輸出', 7:'SG90 伺服輸出', 8:'D4 按鈕手勢', 9:'D27 觸控狀態',
    10:'D33 傾倒狀態', 11:'D13 警示燈輸出', 12:'音訊播放', 13:'低電狀態',
    14:'操作錯誤', 15:'D16 馬達總電源', 16:'D32／D23 端點'
};
const lockPhases = ['待命','閉鎖行程','複查閉鎖端','卡榫卡入','已上鎖','卡榫退出',
    '開鎖行程','複查開鎖端','關鎖前退出卡榫','開機退出卡榫'];
function logValue(record) {
    const value = record.value;
    switch (record.event) {
    case 3: return `斷線原因 ${value}`;
    case 4: return ({
        1:'網頁請求關鎖', 2:'D4 雙擊請求關鎖', 3:'網頁請求開鎖',
        4:'D4 雙擊請求開鎖', 5:'低電保護請求開鎖', 6:'開機尋位開鎖', 7:'停止機構'
    })[value] || `代碼 ${value}`;
    case 5: return lockPhases[value] || `狀態代碼 ${value}`;
    case 6: return value < 0 ? '往開鎖端' : value > 0 ? '往閉鎖端' : '停止';
    case 7: return value ? `角度 ${value}°` : '停止 PWM';
    case 8: return ({1:'單擊短鳴',2:'長按鳴笛',3:'靜音雙擊關鎖',4:'靜音雙擊開鎖',5:'上鎖雙擊靜音（無動作）'})[value] || `代碼 ${value}`;
    case 9: case 10: case 11: case 13: return value ? '啟用／觸發' : '解除／恢復';
    case 12: return ({0:'停止播放',1:'喇叭循環',2:'傾倒警報',3:'喇叭試播',4:'警報試播'})[value] || `代碼 ${value}`;
    case 14: return ({
        1:'其他指令錯誤',2:'機構忙碌',3:'互鎖或端點條件不符',
        4:'低電保護拒絕',5:'機構故障',6:'儲存錯誤',7:'參數無效'
    })[value] || `錯誤代碼 ${value}`;
    case 15: return value ? '總電源開啟' : '總電源關閉';
    case 16: return ({0:'兩端放開',1:'D32 開鎖端觸發',2:'D23 閉鎖端觸發',
        3:'兩端同時觸發',4:'位置未知'})[value] || `狀態代碼 ${value}`;
    default: return `代碼 ${value}`;
    }
}

function renderLogs(snapshot) {
    if (!snapshot || typeof snapshot.enabled !== 'boolean' || !Number.isInteger(snapshot.count) ||
        !Number.isInteger(snapshot.dropped) || !Number.isInteger(snapshot.write_failed) ||
        !Number.isInteger(snapshot.latest_seq) || !Array.isArray(snapshot.entries) ||
        snapshot.entries.some(item => !Number.isInteger(item.seq) || !Number.isInteger(item.event) ||
            !Number.isInteger(item.value) || !Number.isInteger(item.uptime_ms) ||
            !Number.isInteger(item.mv)))
        throw Error('裝置回傳的事件紀錄格式錯誤');
    logSnapshot = snapshot;
    el('logEnabled').checked = snapshot.enabled;
    show('logSummary', `共 ${snapshot.count} 筆｜佇列滿載略過 ${snapshot.dropped}｜寫入失敗 ${snapshot.write_failed}｜顯示第 ${snapshot.count ? logOffset + 1 : 0}–${Math.min(logOffset + snapshot.entries.length, snapshot.count)} 筆`);
    const list = el('eventLogs');
    list.replaceChildren();
    for (const item of snapshot.entries) {
        const row = document.createElement('li');
        const title = document.createElement('strong');
        title.textContent = `${logEventLabels[item.event] || `事件 ${item.event}`}：${logValue(item)}`;
        const time = document.createElement('small');
        const seconds = Math.floor(item.uptime_ms / 1000);
        const elapsed = `${String(Math.floor(seconds / 3600)).padStart(2,'0')}:` +
            `${String(Math.floor(seconds / 60) % 60).padStart(2,'0')}:` +
            `${String(seconds % 60).padStart(2,'0')}.${String(item.uptime_ms % 1000).padStart(3,'0')}`;
        time.textContent = `#${item.seq} ／ 開機後 ${elapsed} ／ ${item.mv ? item.mv + ' mV' : '未校準'}`;
        row.append(title, time);
        list.append(row);
    }
    controls();
}

async function refreshLogs(offset = 0) {
    const link = client;
    if (!link || !state || pending) return;
    const previousOffset = logOffset;
    const previousSummary = el('logSummary').textContent;
    logOffset = offset;
    const job = {};
    pending = job;
    controls();
    try {
        const pageSize = Number(el('logPageSize').value) || LOG_DEFAULT_PAGE_SIZE;
        const snapshot = await fetchLogWindow(command => link.request(command), offset, pageSize, null,
            (received, total) => show('logSummary', `分段讀取事件紀錄：${received} / ${total} 筆`));
        if (client === link && pending === job) {
            logOffset = snapshot.page_offset;
            renderLogs(snapshot);
        }
    } catch (error) {
        if (client === link && pending === job) {
            logOffset = previousOffset;
            show('logSummary', previousSummary);
            show('message', error.message);
        }
    } finally {
        if (pending === job) { pending = null; controls(); }
    }
}

async function requestLogCommand(cmd, topic, feedback) {
    const link = client;
    if (!link || !state || pending) return;
    const job = {};
    pending = job;
    controls();
    show('message', '');
    let applied = false;
    let commandSnapshot;
    try {
        const reply = await link.request({cmd, topic});
        if (client !== link || pending !== job) return;
        applied = true;
        commandSnapshot = reply.data;
        el('logEnabled').checked = commandSnapshot.enabled;
        if (cmd === 'log_clear') {
            logOffset = 0;
            renderLogs(commandSnapshot);
        }
        const pageSize = Number(el('logPageSize').value) || LOG_DEFAULT_PAGE_SIZE;
        const snapshot = await fetchLogWindow(command => link.request(command), 0, pageSize, commandSnapshot,
            (received, total) => show('logSummary', `分段讀取事件紀錄：${received} / ${total} 筆`));
        if (client !== link || pending !== job) return;
        logOffset = snapshot.page_offset;
        renderLogs(snapshot);
        show('message', feedback);
    } catch (error) {
        if (client === link && pending === job) {
            if (!applied && cmd === 'log_enable' && logSnapshot)
                el('logEnabled').checked = logSnapshot.enabled;
            show('message', applied ? `${feedback}；讀取紀錄失敗：${error.message}` : error.message);
        }
    } finally {
        if (pending === job) { pending = null; controls(); }
    }
}

el('saveLogSetting').onclick = () =>
    requestLogCommand('log_enable', el('logEnabled').checked ? '1' : '0', '已更新紀錄設定');
el('refreshLogs').onclick = () => refreshLogs(logOffset);
el('logPageSize').onchange = () => refreshLogs(0);
el('clearLogs').onclick = () => {
    if (confirm('刪除 LittleFS 中全部事件紀錄？此操作無法復原。'))
        requestLogCommand('log_clear', undefined, '事件紀錄已刪除');
};
el('newerLogs').onclick = () =>
    refreshLogs(Math.max(0, logOffset - Number(el('logPageSize').value)));
el('olderLogs').onclick = () =>
    refreshLogs(logOffset + Number(el('logPageSize').value));

el('refreshFiles').onclick = refreshAudioFiles;
el('saveHorn').onclick = () => requestAudioCommand('audio_select', '1_' + el('hornFile').value, '已套用喇叭音檔');
el('saveTilt').onclick = () => requestAudioCommand('audio_select', '2_' + el('tiltFile').value, '已套用傾倒警報音檔');
el('testHorn').onclick = () => action('audio_preview', 'speaker_' + el('hornFile').value, '已送出喇叭單次試播');
el('testTilt').onclick = () => action('audio_preview', 'tilt_' + el('tiltFile').value, '已送出傾倒警報單次試播');
el('upload').onclick = async () => {
    const link = client, file = el('clip').files[0];
    if (!file || file.size > 2000000) return show('message','請選取不超過 2 MB 的音訊來源檔案');
    const name = file.name.replace(/\.[^.]+$/, '').normalize('NFKD').replace(/[\u0300-\u036f]/g, '')
        .toLowerCase().replace(/[^a-z0-9]+/g, '_').replace(/^_+|_+$/g, '').slice(0, 20);
    if (!name || name === 'ding') return show('message','請使用非空檔名，且不可使用內建名稱 ding');
    const job = {};
    pending = job;
    controls();
    try {
        const context = new AudioContext({sampleRate:8000});
        let buffer;
        try { buffer = await context.decodeAudioData(await file.arrayBuffer()); }
        finally { await context.close(); }
        if (!buffer.length) throw Error('音檔沒有可用的音訊資料');
        const pcm = buffer.getChannelData(0);
        await link.request({cmd:'audio_begin',topic:name + '_' + pcm.length});
        for (let i=0; i<pcm.length; i+=192) {
            if (pending !== job) throw Error('上傳已中止');
            const topic = Array.from(pcm.subarray(i,i+192), v => (Math.round(Math.max(-1,Math.min(1,v))*127)&255).toString(16).padStart(2,'0')).join('');
            await link.request({cmd:'audio_chunk',topic});
            show('message', '上傳 ' + Math.min(100, Math.round((i+192)*100/pcm.length)) + '%');
        }
        const reply = await link.request({cmd:'audio_list'});
        if (client === link && pending === job) {
            renderAudioFiles(reply.data);
            show('message', '音檔已保存至 LittleFS：' + name + '.pcm');
        }
    } catch (error) { if (client===link) show('message', error.message); }
    finally { if (pending===job) { pending=null; controls(); } }
};
