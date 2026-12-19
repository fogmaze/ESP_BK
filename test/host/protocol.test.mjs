// Run from the repository root with Node 22 and GCC on PATH.
import test, {after} from 'node:test';
import assert from 'node:assert/strict';
import {execFileSync, spawn} from 'node:child_process';
import {mkdtempSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {createInterface} from 'node:readline';
import {Client, State, JsonLines} from '../../web/js/protocol.js';
import {BluetoothLink, SERVICE, RX, TX} from '../../web/js/ble.js';

const dir = mkdtempSync(join(tmpdir(), 'bk-core-'));
after(() => rmSync(dir, {recursive:true, force:true}));
function compile(mode) {
    const bin = join(dir, mode + '.exe');
    const core = 'components/bk_core';
    execFileSync('gcc', ['-std=c11','-Wall','-Wextra','-Werror','-D__USE_MINGW_ANSI_STDIO=1',
        ...(mode === 'dev' ? ['-DCONFIG_BK_BLE_DEVELOPMENT_MODE=1'] : []),
        '-I'+core+'/include', ...['protocol','ble_security','mock_device'].map(f=>core+'/'+f+'.c'),
        'test/host/runner.c','-o',bin]);
    return bin;
}
const dev = compile('dev'), owner = compile('owner');
const encode = (value, time = 0) => time + ' ' + Buffer.from(value).toString('hex');
const cmd = (id, name, args = {}) => encode(JSON.stringify({id,cmd:name,...args})+'\n');
function run(bin, ...lines) {
    return execFileSync(bin, [], {input:lines.join('\n')+'\n',encoding:'utf8'})
        .split(/\r?\n/).filter(s => s && s !== '.').map(s=>JSON.parse(s));
}

test('split frames, concatenated requests, CRLF, malformed and oversized lines', () => {
    const data = run(dev, encode('{"cmd":"pi'), encode('ng","id":1}\r\n{"id":2,"cmd":"get_battery"}\n'),
        encode('{bad}\n'+'x'.repeat(513)+'\n'), cmd(3,'ping'), cmd(3,'ping'),
        encode('{"id":5,"cmd":"ping","cmd":"unlock"}\n{"id":6,"cmd":"ping"}\0\n'),
        cmd(4,'subscribe',{topic:'invalid'}),cmd(5,'unlock',{authenticated:true}),
        cmd(4294967295,'ping'),cmd(4294967296,'ping'));
    assert.deepEqual(data.map(m=>m.error??m.id), [1,2,'invalid_request','line_too_long',3,
        'duplicate_id','invalid_request','invalid_request','invalid_topic','invalid_request',
        4294967295,'invalid_request']);
    assert.equal(data[1].simulated,true);
    assert.equal(data[1].data.voltage_mv,7840);
});

test('permissions fail closed and neither mode implements remote lock', () => {
    for (const bin of [owner,dev]) {
        const [info,logs,lock,unlock] = run(bin, cmd(1,'get_info'),cmd(2,'get_logs'),cmd(3,'lock'),cmd(4,'unlock'));
        assert.equal(info.data.ble.authenticated,false);
        assert.equal(info.data.ble.security_mode,bin === dev ? 'development' : 'owner');
        assert.equal(logs.error,bin === dev ? 'mode_restricted' : 'authentication_required');
        assert.equal(lock.error,'unknown_command');
        if (bin === dev) assert.equal(unlock.simulated,true);
        else assert.equal(unlock.error,'authentication_required');
    }
    for (const name of ['get_state','get_battery','subscribe','set_config','play_sound','unlock']) {
        assert.equal(run(owner, cmd(1,name))[0].error,'authentication_required');
    }
});

test('unsubscribed requests receive results, repeated unlock cannot re-run', () => {
    const messages = run(dev,cmd(1,'unlock'),cmd(1,'unlock'),cmd(2,'unlock'),650,1100,2000,cmd(3,'unlock'));
    assert.deepEqual(messages.map(m=>m.status??m.error??m.event),
        ['accepted','duplicate_id','busy','unlock_completed','already_unlocked']);
    assert.equal(messages[3].request_id,1);
    assert.equal(messages[3].simulated,true);
});

test('each delta reproduces its full snapshot and matches the simulated deadlines', () => {
    const messages = run(dev,cmd(1,'subscribe',{topic:'state'}),cmd(2,'get_state'),cmd(3,'unlock'),
        cmd(4,'get_state'),649,650,cmd(5,'get_state'),1099,1100,cmd(6,'get_state'),
        1999,2000,cmd(7,'get_state'));
    const state = new State();
    const snapshots = messages.filter(m=>m.data?.uptime_ms !== undefined);
    const patches = messages.filter(m=>m.type==='state');
    assert.deepEqual(patches.map(m=>m.rev),[2,3,4,5]);
    assert.equal(snapshots.length,5);
    state.apply(snapshots[0],true);
    for (const [index,patch] of patches.entries()) {
        assert.equal(patch.simulated,true);
        assert.equal(state.apply(patch),'updated');
        const full = snapshots[index+1];
        assert.equal(full.rev,state.rev);
        assert.deepEqual(state.data,full.data);
    }
    assert.equal(state.data.lock.limit_open,true);
    assert.equal(state.data.lock.motor_running,false);
});

test('disconnection cancels pending transitions, partial frames, IDs and subscriptions', () => {
    const messages = run(dev, cmd(1,'subscribe',{topic:'state'}),cmd(2,'unlock'),
        encode('{"id":12,'),'R',4000,cmd(1,'get_state'),cmd(2,'unlock'));
    assert.equal(messages.length,5);
    assert.equal(messages[3].data.lock.state,'locked');
    assert.equal(messages[3].rev,1);
    assert.equal(messages[4].status,'accepted');
});

test('state gap, stale snapshots, nested fields and byte-wise UTF-8', () => {
    const state = new State();
    state.apply({rev:1,data:{lock:{state:'locked',limit_closed:true}}},true);
    state.apply({rev:2,data:{lock:{state:'disengaging'}}});
    assert.equal(state.data.lock.limit_closed,true);
    assert.equal(state.apply({rev:1,data:{}},true),'old');
    assert.equal(state.apply({rev:4,data:{}}),'gap');
    assert.equal(state.apply({rev:3,data:{}},true),'gap');
    assert.equal(state.apply({rev:4,data:{lock:{state:'unlocked'}}},true),'updated');
    const parser = new JsonLines(), values = [];
    for (const byte of Buffer.from('{"name":"車鎖"}\n{}\n')) parser.feed([byte], m=>values.push(m));
    assert.deepEqual(values,[{name:'車鎖'},{}]);
});

test('Web Bluetooth adapter exchanges real C frames over a fake 20-byte GATT link', async t => {
    const child = spawn(dev, []);
    const lines = createInterface({input:child.stdout})[Symbol.asyncIterator]();
    const tx = new EventTarget(), device = new EventTarget();
    let enabled = false, drop = false;
    tx.startNotifications = async () => { enabled = true; };
    async function step(input) {
        child.stdin.write(input+'\n');
        for (;;) {
            const {value,done} = await lines.next();
            if (done) throw Error('runner exited');
            if (value === '.') return;
            if (drop && JSON.parse(value).rev === 3) continue;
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
        connect: async()=>device.gatt, disconnect:()=>{ enabled=false; },
        getPrimaryService:async id=>{
            assert.equal(id,SERVICE);
            return {getCharacteristic:async id=>id===RX?rx:id===TX?tx:null};
        }
    };
    globalThis.window = {isSecureContext:true};
    Object.defineProperty(navigator,'bluetooth',{configurable:true,value:{requestDevice:async()=>device}});
    const events = [], states = [], logs = [];
    const client = new Client(new BluetoothLink(), {
        event:e=>events.push(e),state:s=>states.push(s.data.lock.state),
        log:(type,data)=>logs.push([type,data]),closed:()=>{}
    });
    t.after(async()=>{
        client.close();
        delete navigator.bluetooth;
        delete globalThis.window;
        const exit = new Promise(resolve=>child.once('exit',resolve));
        child.stdin.end();
        await exit;
    });
    await client.connect();
    assert.equal(client.state.data.keyless.state,'disabled');
    assert.equal(client.state.data.keyless.authenticated,false);
    const reply = await client.request({cmd:'unlock'});
    assert.equal(reply.status,'accepted');
    assert.equal(client.state.data.lock.limit_closed,true);
    drop = true;
    await step(650);
    await step(1100);
    await client.tail;
    assert.equal(client.state.data.lock.position,'between');
    assert.equal(logs.filter(([type,d])=>type==='TX' && d.cmd==='get_state').length,2);
    await step(2000);
    assert.deepEqual(states,['locked','disengaging','unlocking','unlocked']);
    assert.equal(events[0].request_id,reply.id);
    assert.equal(client.state.rev,5);
    device.dispatchEvent(new Event('gattserverdisconnected'));
    assert.ok(client.closed && !enabled);
});
