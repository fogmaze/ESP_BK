import test from 'node:test';
import assert from 'node:assert/strict';

test('connect button requests a chooser on each click and preserves the failing stage', async t => {
    const elements = new Map();
    globalThis.document = {
        getElementById(id) {
            if (!elements.has(id)) elements.set(id, {elements:[{}], replaceChildren() {}});
            return elements.get(id);
        },
        querySelectorAll:()=>[],
        addEventListener() {}
    };
    globalThis.window = {isSecureContext:true};
    const device = new EventTarget();
    device.gatt = {
        connect:async()=>device.gatt,
        disconnect() {},
        getPrimaryService:async()=>{ throw new DOMException('service missing','NotFoundError'); }
    };
    let scans = 0;
    Object.defineProperty(navigator,'bluetooth',{configurable:true,value:{
        getDevices:()=>assert.fail('unexpected cached device lookup'),
        requestDevice:async()=>{
            scans++;
            if (scans === 1) throw 'Bluetooth unavailable';
            if (scans === 2) throw new DOMException('cancelled','NotFoundError');
            return device;
        }
    }});
    t.after(()=>{
        delete navigator.bluetooth;
        delete globalThis.window;
        delete globalThis.document;
    });
    await import('../../web/js/app.js');
    const button = elements.get('connect');
    for (const [index,expected] of [/requestDevice.*Bluetooth unavailable/, /未選取裝置/, /擁有者服務.*service missing/].entries()) {
        const attempt = button.onclick();
        assert.equal(scans,index+1, 'requestDevice must run in the click handler');
        await attempt;
        assert.match(elements.get('message').textContent,expected);
        assert.equal(button.disabled,false);
    }
});
