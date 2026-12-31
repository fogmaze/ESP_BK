import {BluetoothLink} from './ble.js';
import {Client} from './protocol.js?v=lock-diagnostics1';

const el = id => document.getElementById(id);
const show = (id, value) => { el(id).textContent = value ?? '—'; };
const configurations = [
    ['touch', 'touchEnabled', 'drop', 'seconds'],
    ['latch', 'latchEnabled', 'engage', 'release']
];
let client, state, pending, pollTimer, tested;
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
    show('batteryReading', next && `ADC ${next.adc ?? '—'} ／ ${next.mv || '—'} mV ／ ${next.pct >= 0 ? next.pct + '%' : '待校準'} ／ ${next.eco ? '省電' : '一般'}取樣`);
    if (next?.volume !== previous?.volume) el('volume').value = next?.volume ?? '';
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
    show('angle', next?.angle ? next.angle + '°' : null);
    show('pwm', next && (next.pwm ? '保持中' : '停止'));
    show('openLimit', next && (next.limit_open ? '觸發' : '放開'));
    show('closedLimit', next && (next.limit_closed ? '觸發' : '放開'));
    show('fault', next?.fault ? (faultLabels[next.fault] || next.fault) + '，請斷電排除故障後重啟。' : '');
    controls();
}

function controls() {
    const busy = !state || !!pending;
    for (const [key] of configurations) el(key + 'Form').elements[0].disabled = busy || state.pwm;
    for (const id of ['arm','unlock','upload','gain','calibrate','economy']) el(id).disabled = busy || state.pwm;
    el('arm').disabled = el('unlock').disabled = busy;
    const supportsClose = client?.info?.close_enabled;
    show('closeSupport', !state ? '等待裝置連線' : supportsClose === false ? '此韌體支援開鎖與停止，關鎖未啟用。' :
        supportsClose === true ? '此韌體支援開鎖、關鎖與停止。' : '此韌體未回報關鎖能力，操作結果以裝置回覆為準。');
    el('halt').disabled = !state;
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
    el('target').value = 90;
    el('isolated').checked = false;
    show('connection', '未連線');
    show('connect', '連接裝置');
    el('connect').disabled = false;
    for (const key of ['name','version','security']) show(key, null);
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
    } catch (err) { link.close(err.message); }
}

el('connect').onclick = async () => {
    if (client) return client.close();
    const link = new Client(new BluetoothLink(), reason => {
        if (client === link) reset(reason);
    });
    client = link;
    el('connect').disabled = true;
    show('message', '');
    show('connection', '連線中');
    try {
        await link.connect();
        if (client !== link) return;
        if (link.info?.firmware_version !== 'feature-debug-1' || link.info.ble?.security_mode !== 'bench')
            throw Error('此頁需要 feature-debug-1，目前裝置版本為 ' + (link.info?.firmware_version ?? '未知'));
        show('name', link.name);
        show('version', link.info.firmware_version);
        show('security', link.info.ble.encrypted ? '已加密' : '未加密');
        show('connection', '已連線');
        show('connect', '中斷連線');
        el('connect').disabled = false;
        poll(link);
    } catch (err) { link.close(err.name === 'NotFoundError' ? '未選取裝置' : err.message); }
};

async function action(cmd, topic, feedback) {
    const link = client;
    if (!state || (pending && cmd !== 'demo_stop')) return;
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
    } catch (err) {
        if (client === link && pending === request) show('message', err.message);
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
for (const button of document.querySelectorAll('[data-page]')) {
    button.onclick = () => {
        for (const option of document.querySelectorAll('[data-page]')) {
            const selected = option === button;
            el(option.dataset.page).hidden = !selected;
            if (selected) option.setAttribute('aria-current', 'page');
            else option.removeAttribute('aria-current');
        }
        show('message', '');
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
el('gain').onclick = () => el('volume').reportValidity() && action('set_volume', el('volume').value, '已儲存音量');
el('calibrate').onclick = () => action('set_battery', ['reference','empty','full'].map(id => el(id).value).join('_'), '已儲存校準');
el('economy').onclick = () => action('set_economy', state.eco ? '0' : '1', '已更新取樣模式');
el('upload').onclick = async () => {
    const link = client, file = el('clip').files[0], slot = el('slot').value;
    if (!file || file.size > 2000000) return show('message','請選取兩秒以內、低於 2 MB 的音檔');
    const job = {};
    pending = job;
    controls();
    try {
        const context = new OfflineAudioContext(1, 16000, 8000);
        const buffer = await context.decodeAudioData(await file.arrayBuffer());
        if (!buffer.length || buffer.length > 16000) throw Error('音檔長度須在兩秒內');
        const pcm = buffer.getChannelData(0);
        await link.request({cmd:'audio_begin',topic:slot + '_' + pcm.length});
        for (let i=0; i<pcm.length; i+=192) {
            if (pending !== job) throw Error('上傳已中止');
            const topic = Array.from(pcm.subarray(i,i+192), v => (Math.round(Math.max(-1,Math.min(1,v))*127)&255).toString(16).padStart(2,'0')).join('');
            await link.request({cmd:'audio_chunk',topic});
            show('message', '上傳 ' + Math.min(100, Math.round((i+192)*100/pcm.length)) + '%');
        }
    } catch (error) { if (client===link) show('message', error.message); }
    finally { if (pending===job) { pending=null; controls(); } }
};
