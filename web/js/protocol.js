const encoder = new TextEncoder();
const REQUEST_ID_KEY = 'bk-esp-request-id';
const MAX_REQUEST_ID = 0xffffffff;

export function errorText(error) {
    const detail = typeof error === 'string' ? error : error?.message;
    const name = error?.name && error.name !== 'Error' ? error.name : '';
    return [name, detail].filter(Boolean).join(' · ') || '瀏覽器未提供錯誤原因';
}

const errors = {
    stationary_unverified:'連線裝置使用舊版韌體，該版本未啟用關鎖', reserve_required:'電池讀值偏低，請先充電',
    check_interlocks:'目前鎖芯狀態無法執行此動作，請查看端點、卡榫與故障讀值',
    mechanism_fault:'機構已故障停機，請查看硬體資訊的故障原因',
    already_locked:'鎖具已完成關鎖',
    limit_unstable:'端點訊號尚未穩定',
    stale_limit:'行程逾時後端點尚未變化，請核對鎖芯位置與接點',
    at_closed_limit:'D23 閉鎖端已觸發，請先開鎖至 D32',
    open_limit_required:'尚未確認 D32 開鎖端，請先按「開鎖」完成定位',
    mechanism_busy:'機構測試進行中', invalid_clip:'音檔樣本數格式錯誤', invalid_chunk:'音檔分塊錯誤，請重新上傳',
    invalid_filename:'檔名僅能使用小寫英文字母、數字與底線，最多 20 字',
    file_exists:'此檔名已存在，請先刪除未使用的檔案或更換檔名',
    file_not_found:'找不到指定音檔，請重新整理清單',
    file_in_use:'此音檔正被喇叭或傾倒警報使用，請先更換設定再刪除',
    default_file:'內建 ding 音檔不可覆寫或刪除',
    file_limit:'LittleFS 音檔數量已達上限（16 個）',
    insufficient_space:'LittleFS 保留空間不足，請刪除未使用的音檔後重試',
    audio_busy:'目前有其他音訊正在播放，請稍後再試播',
    audio_muted:'音訊目前靜音，請確認音量與電量設定',
    too_many_files:'LittleFS 中的音檔數量超出支援上限',
    filesystem_error:'LittleFS 讀寫失敗',
    response_too_long:'裝置回傳資料過長，請減少單次讀取項目',
    invalid_calibration:'請確認空電、滿電與電表讀值範圍', adc_unavailable:'目前無有效 D34 讀值',
    invalid_config:'參數超出允許範圍', stop_pwm_first:'請先停止 PWM',
    storage_error:'裝置儲存失敗', latch_disabled:'請先啟用並儲存卡榫校正設定',
    invalid_angle:'角度須為 45–135°', check_limits:'請檢查端點按鈕',
    unknown_command:'未知指令', invalid_request:'請求格式錯誤', invalid_topic:'參數格式錯誤',
    duplicate_id: '請求編號重複', line_too_long: '訊息過長'
};

function nextRequestId(step = 1) {
    const storage = globalThis.localStorage;
    const saved = storage.getItem(REQUEST_ID_KEY);
    const previous = saved === null ? 0 : Number(saved);
    if (saved !== null && (!/^[1-9]\d*$/.test(saved) || !Number.isSafeInteger(previous) ||
        previous > MAX_REQUEST_ID)) {
        throw Error('瀏覽器保存的請求編號無效，請清除本站資料後重新連線');
    }
    if (previous === MAX_REQUEST_ID)
        throw Error('請求編號已用盡，請重新啟動裝置後清除本站資料');
    const id = Math.min(previous + step, MAX_REQUEST_ID);
    storage.setItem(REQUEST_ID_KEY, String(id));
    return id;
}

export class JsonLines {
    buffer = new Uint8Array(1024);
    length = 0;
    decoder = new TextDecoder('utf-8', {fatal: true});

    feed(bytes, deliver) {
        for (const byte of bytes) {
            if (byte === 10) {
                const line = this.buffer.subarray(0, this.length);
                this.length = 0;
                if (line.length) deliver(JSON.parse(this.decoder.decode(line)));
            } else {
                if (this.length === this.buffer.length) throw Error('裝置傳回的訊息過長');
                this.buffer[this.length++] = byte;
            }
        }
    }
}

export class Client {
    lines = new JsonLines();
    tail = Promise.resolve();
    closed = false;

    constructor(link, onClose, onProgress = () => {}) {
        this.link = link;
        this.onClose = onClose;
        this.onProgress = onProgress;
    }

    async connect() {
        this.name = await this.link.open(bytes => {
            if (this.closed) return;
            try { this.lines.feed(bytes, msg => this.receive(msg)); }
            catch (err) { this.close(err.message); }
        }, reason => this.close(reason), stage => this.onProgress(stage));
        if (this.link.authorized) {
            this.onProgress('正在讀取裝置資訊（get_info）');
            this.info = (await this.request({cmd:'get_info'})).data;
        }
    }

    request(command) {
        const task = this.tail.then(() => this.send(command));
        this.tail = task.catch(() => {});
        return task;
    }

    async send(command) {
        if (!command || !/^[a-z_0-9]{1,39}$/.test(command.cmd) || typeof command.cmd !== 'string') {
            throw Error('請輸入包含 cmd 的 JSON 物件');
        }
        if (Object.keys(command).some(k => !['id','cmd','topic'].includes(k))) {
            throw Error('目前只支援 cmd 與 topic，id 由網頁編排');
        }
        let step = 1;
        for (;;) {
            if (this.closed) throw Error('連線已中斷');
            const request = {...command, id: nextRequestId(step)};
            const bytes = encoder.encode(JSON.stringify(request) + '\n');
            if (bytes.length > 513) throw Error('指令超過 512 bytes');
            const response = new Promise((resolve, reject) => {
                const timer = setTimeout(() => this.close(`${request.cmd} 回覆逾時，請重新連線`), 6000);
                this.pending = {resolve, reject, timer, request};
            });
            // Wait for both the last GATT write and its response before sending again.
            const write = this.link.write(bytes).catch(err => {
                this.close(`寫入 ${request.cmd} 失敗（${errorText(err)}）`);
                throw err;
            });
            try {
                const [, result] = await Promise.all([write, response]);
                return result;
            } catch (err) {
                if (this.closed || err?.code !== 'duplicate_id') throw err;
                // A rejection notification can precede completion of the final write.
                await write;
                step *= 2;
            }
        }
    }

    receive(msg) {
        const p = this.pending;
        if (!p || (msg.id !== p.request.id && msg.id !== null)) return;
        clearTimeout(p.timer);
        this.pending = null;
        if (msg.ok) p.resolve(msg);
        else {
            const error = Error(errors[msg.error] || msg.error || '指令遭拒');
            if (msg.id === p.request.id) error.code = msg.error;
            p.reject(error);
        }
    }

    close(reason = '已中斷連線') {
        if (this.closed) return;
        this.closed = true;
        if (this.pending) {
            clearTimeout(this.pending.timer);
            this.pending.reject(Error(reason));
            this.pending = null;
        }
        this.link.close();
        this.onClose(reason);
    }
}
