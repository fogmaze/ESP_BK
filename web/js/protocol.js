const encoder = new TextEncoder();
const errors = {
    audio_unavailable:'音效尚未就緒，請檢查 ESP32 開機紀錄',
    invalid_origin:'請選擇齒條起點',
    check_limits:'請檢查端點按鈕', origin_mismatch:'起點與端點訊號不符',
    local_confirmation_required:'請重新確認起點並啟用實體控制',
    mode_restricted: '開發模式未開放此操作', authentication_required: '請先驗證擁有者',
    unknown_command: '未知指令', invalid_request: '請求格式錯誤', invalid_topic: '訂閱主題錯誤',
    busy: '動作進行中', already_unlocked: '已開鎖', already_locked: '已上鎖',
    duplicate_id: '請求編號重複', line_too_long: '訊息過長'
};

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

function merge(base, patch) {
    if (!patch || typeof patch !== 'object' || Array.isArray(patch)) return patch;
    const next = {...base};
    for (const [key, value] of Object.entries(patch)) {
        if (key === '__proto__' || key === 'constructor' || key === 'prototype') continue;
        next[key] = merge(next[key], value);
    }
    return next;
}

export class State {
    rev = null;
    data = null;
    missing = 0;

    apply(message, snapshot = false) {
        const {rev, data} = message;
        if (!Number.isSafeInteger(rev) || rev < 0 || !data || typeof data !== 'object') {
            throw Error('裝置狀態格式錯誤');
        }
        if (this.rev !== null && rev < this.rev) return 'old';
        if (!snapshot) {
            if (rev === this.rev) return 'old';
            if (this.rev === null || rev !== this.rev + 1 || this.missing) {
                this.missing = Math.max(this.missing, rev);
                return 'gap';
            }
        } else if (rev < this.missing) return 'gap';
        this.data = snapshot ? data : merge(this.data, data);
        this.rev = rev;
        this.missing = 0;
        return 'updated';
    }
}

// One in-flight request per connection. Events and patches may arrive at any time.
export class Client {
    state = new State();
    lines = new JsonLines();
    tail = Promise.resolve();
    id = 0;
    closed = false;

    constructor(link, handlers) {
        this.link = link;
        this.handlers = handlers;
    }

    async connect() {
        this.name = await this.link.open(bytes => {
            if (this.closed) return;
            try { this.lines.feed(bytes, msg => this.receive(msg)); }
            catch (err) { this.close(err.message); }
        }, () => this.close('藍牙連線已中斷'));
        await this.request({cmd: 'get_info'});
        if (this.info.ble.security_mode === 'development') {
            await this.request({cmd: 'subscribe', topic: 'state'});
            await this.request({cmd: 'get_state'});
        }
    }

    request(command) {
        const task = this.tail.then(() => this.send(command));
        this.tail = task.catch(() => {});
        return task;
    }

    async send(command) {
        if (this.closed) throw Error('連線已中斷');
        if (!command || !/^[a-z_0-9]{1,39}$/.test(command.cmd) || typeof command.cmd !== 'string') {
            throw Error('請輸入包含 cmd 的 JSON 物件');
        }
        if (Object.keys(command).some(k => !['id','cmd','topic'].includes(k))) {
            throw Error('目前只支援 cmd 與 topic，id 由網頁編排');
        }
        if (['unlock','simulate_lock'].includes(command.cmd) && this.info?.ble.security_mode !== 'development') {
            throw Error('僅開放開發版模擬操作');
        }
        if (command.cmd === 'simulate_lock' && this.info?.simulate_lock !== true) {
            throw Error('請使用新版 BLE 展示韌體');
        }
        const request = {...command, id: ++this.id};
        const bytes = encoder.encode(JSON.stringify(request) + '\n');
        if (bytes.length > 513) throw Error('指令超過 512 bytes');
        if (!command.cmd.startsWith('demo_')) this.handlers.log('TX', request);
        const response = new Promise((resolve, reject) => {
            const timer = setTimeout(() => this.close('裝置回覆逾時，請重新連線'), 6000);
            this.pending = {resolve, reject, timer, request};
        });
        // Wait for both the last GATT write and its response before sending again.
        const write = this.link.write(bytes).catch(err => { this.close(err.message); throw err; });
        const [, result] = await Promise.all([write, response]);
        return result;
    }

    receive(msg) {
        if (!this.pending?.request.cmd.startsWith('demo_')) this.handlers.log('RX', msg);
        if (msg.type === 'state') return this.update(msg, false);
        if (msg.type === 'event') return this.handlers.event(msg);
        const p = this.pending;
        if (!p || (msg.id !== p.request.id && msg.id !== null)) return;
        if (msg.ok) {
            if (p.request.cmd === 'get_info') {
                if (!msg.data?.ble?.security_mode) throw Error('裝置未提供模式');
                this.info = msg.data;
            }
            if (p.request.cmd === 'get_state') this.update(msg, true);
        }
        clearTimeout(p.timer);
        this.pending = null;
        if (msg.ok) p.resolve(msg);
        else p.reject(Error(errors[msg.error] || msg.error || '指令遭拒'));
    }

    update(msg, snapshot) {
        if (this.info?.ble.security_mode !== 'development' || msg.simulated !== true) {
            throw Error('收到非預期的狀態來源');
        }
        const status = this.state.apply(msg, snapshot);
        if (status === 'updated') this.handlers.state(this.state);
        if (status === 'gap' && !this.syncing) {
            this.handlers.log('SYS', '版本不連續，重新取得快照');
            this.syncing = true;
            this.request({cmd:'get_state'}).then(() => {
                if (this.state.missing) this.close('無法同步裝置狀態');
            }).catch(err => this.close(err.message)).finally(() => { this.syncing = false; });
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
        this.handlers.closed(reason);
    }
}
