// Run from the repository root with Node 22 and GCC on PATH.
import test, {after} from 'node:test';
import assert from 'node:assert/strict';
import {execFileSync, spawn} from 'node:child_process';
import {mkdtempSync, rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {createInterface} from 'node:readline';
import {Client, JsonLines} from '../../web/js/protocol.js';
import {BluetoothLink, SERVICE, RX, TX} from '../../web/js/ble.js';

const dir = mkdtempSync(join(tmpdir(), 'bk-core-'));
after(() => rmSync(dir, {recursive:true, force:true}));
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

test('settings reach the handler and a repeated stop remains available', () => {
    const result = run(bin, cmd(1,'set_touch',{topic:'1_20_10'}),
        cmd(2,'set_latch',{topic:'1_88_103'}), cmd(3,'set_battery_threshold',{topic:'15'}),
        cmd(4,'demo_stop'), cmd(3,'demo_state'));
    assert.deepEqual(result[0].data,{cmd:'set_touch',topic:'1_20_10'});
    assert.deepEqual(result[1].data,{cmd:'set_latch',topic:'1_88_103'});
    assert.deepEqual(result[2].data,{cmd:'set_battery_threshold',topic:'15'});
    assert.equal(result[3].ok,true);
    assert.equal(result[4].error,'duplicate_id');
});

test('Web Bluetooth adapter exchanges real C frames over a fake 20-byte GATT link', async t => {
    const child = spawn(bin, []);
    const lines = createInterface({input:child.stdout})[Symbol.asyncIterator]();
    const tx = new EventTarget(), device = new EventTarget();
    let enabled = false;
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
        connect: async()=>device.gatt, disconnect:()=>{ enabled=false; },
        getPrimaryService:async id=>{
            assert.equal(id,SERVICE);
            return {getCharacteristic:async id=>id===RX?rx:id===TX?tx:null};
        }
    };
    globalThis.window = {isSecureContext:true};
    Object.defineProperty(navigator,'bluetooth',{configurable:true,value:{requestDevice:async()=>device}});
    const client = new Client(new BluetoothLink(), () => {});
    t.after(async()=>{
        client.close();
        delete navigator.bluetooth;
        delete globalThis.window;
        const exit = new Promise(resolve=>child.once('exit',resolve));
        child.stdin.end();
        await exit;
    });
    await client.connect();
    assert.equal(client.info.close_enabled,true);
    assert.equal(client.info.firmware_version,'feature-debug-1');
    assert.equal((await client.request({cmd:'ping'})).data.pong,true);
    await assert.rejects(client.request({cmd:'unlock'}), /未知指令/);
    device.dispatchEvent(new Event('gattserverdisconnected'));
    assert.ok(client.closed && !enabled);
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
