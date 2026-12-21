// Optional browser-only transport. No Bluetooth access, storage or hardware.
const wait = ms => new Promise(resolve => setTimeout(resolve, ms));
export class PreviewLink {
    timers = [];
    rev = 1;
    data = {
        lock: {state:'locked', position:'closed', limit_open:false, limit_closed:true,
               motor_running:false, servo_powered:false},
        keyless: {state:'disabled', connected:true, authenticated:false},
        battery: {voltage_mv:7840, percent:76, state:'normal'}, power:{mode:'locked'},
        tilt:{active:false, calibrating:false}, alarm:{active:false}, audio:{playing:false, amplifier:false},
        touch:{active:false}, button:{pressed:false}, errors:[], uptime_ms:0
    };

    async open(onBytes) {
        this.onBytes = onBytes;
        this.start = performance.now();
        return '離線預覽';
    }

    emit(message) {
        if (!this.closed) this.onBytes(new TextEncoder().encode(JSON.stringify(message) + '\n'));
    }

    async write(bytes) {
        await wait(35);
        if (this.closed) return;
        const {cmd, id, topic} = JSON.parse(new TextDecoder().decode(bytes));
        const ok = {id, ok:true};
        const reject = error => this.emit({id, ok:false, error});
        if (cmd !== 'subscribe' && topic !== undefined) return reject('invalid_topic');
        switch (cmd) {
        case 'get_info':
            return this.emit({...ok, data:{firmware_version:'preview', simulate_lock:true, ble:{
                security_mode:'development', connected:false, pairing_required:false, encrypted:false,
                bonded:false, authenticated:false, max_connections:1
            }}});
        case 'ping': return this.emit({...ok, data:{pong:true}});
        case 'subscribe':
            if (topic !== 'state') return reject('invalid_topic');
            this.subscribed = true;
            return this.emit(ok);
        case 'get_state':
            this.data.uptime_ms = Math.round(performance.now() - this.start);
            return this.emit({...ok, simulated:true, rev:this.rev, data:this.data});
        case 'get_battery': return this.emit({...ok, simulated:true, data:this.data.battery});
        case 'unlock':
        case 'simulate_lock': {
            const locking = cmd === 'simulate_lock';
            const state = this.data.lock.state;
            if (state !== (locking ? 'unlocked' : 'locked')) {
                return reject(state === 'locked' ? 'already_locked' : state === 'unlocked' ? 'already_unlocked' : 'busy');
            }
            this.emit({...ok, simulated:true, status:'accepted'});
            this.animate(id, locking);
            return;
        }
        default:
            return reject(['get_logs','get_config','set_config','sync_time','play_sound',
                'tilt_calibration_start','tilt_calibration_stop'].includes(cmd)
                ? 'mode_restricted' : 'unknown_command');
        }
    }

    animate(id, locking) {
        const steps = locking ? [
            [0, {lock:{state:'locking',motor_running:true}}],
            [450, {lock:{position:'between',limit_open:false}}],
            [1350, {lock:{state:'engaging',position:'closed',limit_closed:true,motor_running:false,servo_powered:true}}],
            [2000, {lock:{state:'locked',servo_powered:false},power:{mode:'locked'}}]
        ] : [
            [0, {lock:{state:'disengaging',servo_powered:true}, power:{mode:'active'}}],
            [650, {lock:{state:'unlocking',motor_running:true,servo_powered:false}}],
            [1100, {lock:{position:'between',limit_closed:false}}],
            [2000, {lock:{state:'unlocked',position:'open',limit_open:true,motor_running:false}}]
        ];
        this.timers = steps.map(([delay, data]) => setTimeout(() => {
            for (const key of Object.keys(data)) Object.assign(this.data[key], data[key]);
            this.rev++;
            if (this.subscribed) this.emit({type:'state', simulated:true, rev:this.rev, data});
            if (data.lock.state === (locking ? 'locked' : 'unlocked')) {
                this.emit({type:'event', event:locking ? 'lock_completed' : 'unlock_completed', request_id:id, simulated:true, source:'preview'});
            }
        }, delay));
    }

    close() {
        this.closed = true;
        this.timers.forEach(clearTimeout);
    }
}
