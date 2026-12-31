import {BluetoothLink} from './ble.js';
import {Client} from './protocol.js';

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
    if (s.pwm) return '卡榫校正中';
    if (s.limit_open) return '開鎖端觸發';
    if (s.limit_closed) return '閉鎖端觸發，卡榫位置未確認';
    return '待命，鎖芯位置未知';
}

function display(next) {
    const previous = state;
    state = next;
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
    const canTest = !busy && state.latch_cfg[0] && !state.fault && !state.limit_open && !state.limit_closed;
    el('isolated').disabled = !state;
    el('target').disabled = el('useIn').disabled = el('useOut').disabled = busy;
    el('try').disabled = !canTest || !el('isolated').checked;
    el('markIn').disabled = el('markOut').disabled = !canTest || !el('isolated').checked || !tested || tested !== state.angle;
    el('stop').disabled = !state;
    document.querySelector('[data-page="touch"]').disabled = !!state?.pwm || !!pending;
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
