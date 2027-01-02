// Run from the repository root with Node 22 and GCC on PATH.
import test, {after} from 'node:test';
import assert from 'node:assert/strict';
import {execFileSync, spawn} from 'node:child_process';
import {mkdtempSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {createInterface} from 'node:readline';
import {Client, JsonLines} from '../../web/js/protocol.js';
import {BluetoothLink, SERVICE, OWNER_SERVICE, RX, TX} from '../../web/js/ble.js';

const dir = mkdtempSync(join(tmpdir(), 'bk-core-'));
const requestIdValues = new Map();
const previousStorage = Object.getOwnPropertyDescriptor(globalThis, 'localStorage');
Object.defineProperty(globalThis, 'localStorage', {
    configurable:true,
    value:{
        getItem:key=>requestIdValues.get(key) ?? null,
        setItem:(key,value)=>requestIdValues.set(key,String(value))
    }
});
after(() => {
    rmSync(dir, {recursive:true, force:true});
    if (previousStorage) Object.defineProperty(globalThis, 'localStorage', previousStorage);
    else delete globalThis.localStorage;
});
const bin = join(dir,'protocol.exe');
execFileSync('gcc', ['-std=c11','-Wall','-Wextra','-Werror','-D__USE_MINGW_ANSI_STDIO=1',
    '-Icomponents/bk_core/include','components/bk_core/protocol.c','test/host/runner.c','-o',bin]);
const encode = value => Buffer.from(value).toString('hex');
const cmd = (id, name, args = {}) => encode(JSON.stringify({id,cmd:name,...args})+'\n');
function run(bin, ...lines) {
    return execFileSync(bin, [], {input:lines.join('\n')+'\n',encoding:'utf8'})
        .split(/\r?\n/).filter(s => s && s !== '.').map(s=>JSON.parse(s));
}

test('split frames, concatenated requests, CRLF, malformed and oversized lines', () => {
    const data = run(bin, encode('{"cmd":"pi'), encode('ng","id":1}\r\n{"id":2,"cmd":"get_info"}\n'),
        encode('{bad}\n'+'x'.repeat(513)+'\n'), cmd(3,'ping'), cmd(3,'ping'),
        encode('{"id":5,"cmd":"ping","cmd":"unlock"}\n{"id":6,"cmd":"ping"}\0\n'),
        cmd(4,'subscribe',{topic:'invalid'}),cmd(5,'unlock',{authenticated:true}),
        cmd(4294967295,'ping'),cmd(4294967296,'ping'));
    assert.deepEqual(data.map(m=>m.error??m.id), [1,2,'invalid_request','line_too_long',3,
        'duplicate_id','invalid_request','invalid_request','invalid_topic','invalid_request',
        4294967295,'invalid_request']);
    assert.equal(data[1].data.firmware_version,'feature-debug-1');
    assert.equal(run(bin,cmd(1,'lock'))[0].error,'unknown_command');
});

test('byte-wise UTF-8', () => {
    const parser = new JsonLines(), values = [];
    for (const byte of Buffer.from('{"name":"車鎖"}\n{}\n')) parser.feed([byte], m=>values.push(m));
    assert.deepEqual(values,[{name:'車鎖'},{}]);
});

async function checkReconnect(timing) {
    requestIdValues.clear();
    let lastId = 40, receive;
    const makeLink = () => ({
        authorized:true,
        open:async onBytes=>{ receive = onBytes; return 'BK_ESP'; },
        write:async bytes=>{
            const request = JSON.parse(new TextDecoder().decode(bytes));
            const response = request.id <= lastId
                ? {id:request.id,ok:false,error:'duplicate_id'}
                : (lastId = request.id, {id:request.id,ok:true,
                    data:{firmware_version:'feature-debug-1'}});
            const notify = () => receive(new TextEncoder().encode(JSON.stringify(response)+'\n'));
            if (timing === 'before') notify();
            else setImmediate(notify);
        },
        close:()=>{}
    });
    const first = new Client(makeLink(),()=>{});
    await first.connect();
    first.close();
    const second = new Client(makeLink(),()=>{});
    await second.connect();
    assert.ok(lastId > 40);
    assert.equal(Number(requestIdValues.get('bk-esp-request-id')), lastId);
    second.close();
}

test('retries duplicate IDs notified before write completion', () => checkReconnect('before'));
test('retries duplicate IDs notified after write completion', () => checkReconnect('after'));

test('a duplicate rejection cannot retry a command after disconnect', async () => {
    let writes = 0;
    const client = new Client({
        write:async bytes=>{
            if (++writes > 1) throw Error('unexpected write after disconnect');
            const {id} = JSON.parse(new TextDecoder().decode(bytes));
            client.receive({id,ok:false,error:'duplicate_id'});
            client.close('測試斷線');
        },
        close:()=>{}
    },()=>{});
    await assert.rejects(client.request({cmd:'bench_close'}));
    assert.equal(writes,1);
});

test('never retries a command on an uncorrelated duplicate rejection', async () => {
    let writes = 0;
    const client = new Client({
        write:async()=>{
            if (++writes > 1) throw Error('unexpected retry');
            client.receive({id:null,ok:false,error:'duplicate_id'});
        },
        close:()=>{}
    },()=>{});
    await assert.rejects(client.request({cmd:'bench_unlock'}), /請求編號重複/);
    assert.equal(writes,1);
    client.close();
});

test('settings reach the handler and a repeated stop remains available', () => {
    const result = run(bin, cmd(1,'set_touch',{topic:'1_20_10'}),
        cmd(2,'set_latch',{topic:'1_88_103'}), cmd(3,'set_travel_timeout',{topic:'2500'}),
        cmd(4,'set_power_mode',{topic:'1'}), cmd(5,'set_battery_threshold',{topic:'15'}),
        cmd(6,'set_keyless',{topic:'1'}), cmd(7,'set_auto_lock',{topic:'1'}),
        cmd(8,'demo_stop'), cmd(4,'demo_state'));
    assert.deepEqual(result[0].data,{cmd:'set_touch',topic:'1_20_10'});
    assert.deepEqual(result[1].data,{cmd:'set_latch',topic:'1_88_103'});
    assert.deepEqual(result[2].data,{cmd:'set_travel_timeout',topic:'2500'});
    assert.deepEqual(result[3].data,{cmd:'set_power_mode',topic:'1'});
    assert.deepEqual(result[4].data,{cmd:'set_battery_threshold',topic:'15'});
    assert.deepEqual(result[5].data,{cmd:'set_keyless',topic:'1'});
    assert.deepEqual(result[6].data,{cmd:'set_auto_lock',topic:'1'});
    assert.equal(result[7].ok,true);
    assert.equal(result[8].error,'duplicate_id');
});

test('Web Bluetooth adapter exchanges real C frames over a fake 20-byte GATT link', async t => {
    const child = spawn(bin, []);
    const lines = createInterface({input:child.stdout})[Symbol.asyncIterator]();
    const tx = new EventTarget(), device = new EventTarget();
    let enabled = false, connections = 0;
    const ownerStatus = {readValue:async()=>{
        const bytes = Uint8Array.of(1,1,1,0);
        return new DataView(bytes.buffer);
    }};
    tx.startNotifications = async () => { enabled = true; };
    async function step(input) {
        child.stdin.write(input+'\n');
        for (;;) {
            const {value,done} = await lines.next();
            if (done) throw Error('runner exited');
            if (value === '.') return;
            const bytes = Buffer.from(value+'\n');
            for (let i=0; i<bytes.length; i+=20) {
                tx.value = new DataView(bytes.buffer,bytes.byteOffset+i,Math.min(20,bytes.length-i));
                tx.dispatchEvent(new Event('characteristicvaluechanged'));
            }
        }
    }
    const rx = {writeValueWithResponse: async bytes=>{
        assert.ok(enabled && bytes.length<=20);
        await step(encode(bytes));
    }};
    device.name = 'BK_ESP';
    device.gatt = {
        connect: async()=>{ connections++; return device.gatt; }, disconnect:()=>{ enabled=false; },
        getPrimaryService:async id=>{
            if (id===OWNER_SERVICE)
                return {getCharacteristic:async uuid=>uuid.includes('6e400102')
                    ?ownerStatus:{writeValueWithResponse:async()=>{}}};
            assert.equal(id,SERVICE);
            return {getCharacteristic:async id=>id===RX?rx:id===TX?tx:null};
        }
    };
    globalThis.window = {isSecureContext:true};
    let requestOptions;
    const progress = [];
    let closeReason;
    Object.defineProperty(navigator,'bluetooth',{configurable:true,value:{
        requestDevice:async options=>{requestOptions=options;return device;}
    }});
    const client = new Client(new BluetoothLink(), reason=>{closeReason=reason;},
        stage=>progress.push(stage));
    t.after(async()=>{
        client.close();
        delete navigator.bluetooth;
        delete globalThis.window;
        const exit = new Promise(resolve=>child.once('exit',resolve));
        child.stdin.end();
        await exit;
    });
    await client.connect();
    assert.equal(connections,1);
    assert.deepEqual(requestOptions.filters,[{services:[SERVICE]}]);
    assert.equal(client.link.selectionMethod,'requestDevice');
    assert.match(progress[0],/等待裝置掃描選單/);
    assert.match(progress[1],/已選取 BK_ESP/);
    assert.equal(client.info.close_enabled,true);
    assert.equal(client.info.firmware_version,'feature-debug-1');
    assert.equal((await client.request({cmd:'ping'})).data.pong,true);
    await assert.rejects(client.request({cmd:'unlock'}), /未知指令/);
    device.dispatchEvent(new Event('gattserverdisconnected'));
    assert.ok(client.closed && !enabled);
    assert.match(closeReason,/管理資料通知已啟用/);
});

test('Web Bluetooth always opens the device chooser, including for previously permitted devices', async t => {
    const device = new EventTarget();
    const status = Uint8Array.of(0,0,0,0);
    device.name = 'BK_ESP';
    device.gatt = {
        connect:async()=>device.gatt,
        disconnect:()=>{},
        getPrimaryService:async id=>{
            assert.equal(id,OWNER_SERVICE);
            return {getCharacteristic:async uuid=>uuid.includes('6e400102')
                ? {readValue:async()=>new DataView(status.buffer)}
                : {writeValueWithResponse:async()=>{}}};
        }
    };
    globalThis.window = {isSecureContext:true};
    Object.defineProperty(navigator,'bluetooth',{configurable:true,value:{
        getDevices:async()=>assert.fail('must use the device chooser'),
        requestDevice:async options=>{
            assert.deepEqual(options.filters,[{services:[SERVICE]}]);
            return device;
        }
    }});
    const link = new BluetoothLink();
    t.after(()=>{
        link.close();
        delete navigator.bluetooth;
        delete globalThis.window;
    });
    await link.open(()=>{},()=>{});
    assert.equal(link.device,device);
    assert.equal(link.selectionMethod,'requestDevice');
    assert.equal(link.ownerStatus.bound,false);
});

test('unbound Bluetooth page can bind, wait for pairing, then enable management GATT', async t => {
    let status = Uint8Array.of(0,0,0,0);
    let notifications = false;
    const tx = new EventTarget(), device = new EventTarget();
    tx.startNotifications = async () => { notifications = true; };
    const rx = {writeValueWithResponse:async()=>{}};
    const action = {writeValueWithResponse:async value=>{
        assert.deepEqual([...value],[1]);
        status = Uint8Array.of(1,1,1,0);
    }};
    const ownerService = {getCharacteristic:async id=>
        id.includes('6e400102') ? {readValue:async()=>new DataView(status.buffer)} : action};
    const uartService = {getCharacteristic:async id=>id===RX?rx:id===TX?tx:null};
    device.name = 'BK_ESP';
    device.gatt = {
        connected:true,
        connect:async()=>device.gatt,
        disconnect:()=>{notifications=false;},
        getPrimaryService:async id=>id===OWNER_SERVICE?ownerService:uartService
    };
    globalThis.window = {isSecureContext:true};
    Object.defineProperty(navigator,'bluetooth',{configurable:true,value:{requestDevice:async()=>device}});
    const link = new BluetoothLink();
    t.after(()=>{
        link.close();
        delete navigator.bluetooth;
        delete globalThis.window;
    });
    await link.open(()=>{},()=>{});
    assert.equal(link.authorized,undefined);
    assert.equal(link.ownerStatus.bound,false);
    await link.bindOwner();
    assert.equal(link.authorized,true);
    assert.equal(link.ownerStatus.owner,true);
    assert.equal(notifications,true);
});

test('bench and audio commands respect the line boundary and direct lock is rejected', () => {
    const chunk = '7f'.repeat(192);
    const replies = run(bin,cmd(1,'audio_begin',{topic:'1_192'}),cmd(2,'audio_chunk',{topic:chunk}),
        cmd(3,'audio_chunk',{topic:chunk+'00'}),cmd(4,'bench_close'),cmd(5,'bench_unlock'),cmd(6,'lock'));
    assert.equal(replies[1].data.topic,chunk);
    assert.deepEqual(replies.map(r=>r.error ?? r.id),[1,2,'invalid_request',4,5,'unknown_command']);
});

test('LittleFS audio management commands accept file topics and a topic-free listing', () => {
    const replies = run(bin,cmd(1,'audio_list'),cmd(2,'audio_delete',{topic:'bell'}),
        cmd(3,'audio_select',{topic:'2_bell'}),cmd(4,'audio_begin',{topic:'bell_16001'}),
        cmd(5,'audio_preview',{topic:'tilt_bell'}),cmd(6,'set_tilt_volume',{topic:'42'}));
    assert.deepEqual(replies.map(reply=>reply.data?.cmd),[
        'audio_list','audio_delete','audio_select','audio_begin','audio_preview','set_tilt_volume'
    ]);
});

test('event log commands route paged reads, settings and clearing', () => {
    const replies = run(bin, cmd(1,'log_list',{topic:'0'}), cmd(2,'log_enable',{topic:'1'}),
        cmd(3,'log_clear'), cmd(4,'log_clear',{topic:'0'}));
    assert.deepEqual(replies.slice(0,3).map(reply=>reply.data?.cmd),
        ['log_list','log_enable','log_clear']);
    assert.equal(replies[3].error,'invalid_topic');
});
