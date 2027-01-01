import test from 'node:test';
import assert from 'node:assert/strict';
import {fetchLogWindow} from '../../web/js/log_reader.js';

function snapshot(records, offset) {
    return {
        enabled:true,
        count:records.length,
        dropped:0,
        write_failed:0,
        latest_seq:records[0]?.seq ?? 0,
        entries:records.slice(offset, offset + 4)
    };
}

test('reads a 30-record window in four-record BLE segments from newest first', async () => {
    const records = Array.from({length:40}, (_, index) => ({seq:40-index, event:1,
        value:0, uptime_ms:index, mv:4000}));
    const offsets = [];
    const result = await fetchLogWindow(async request => {
        const offset = Number(request.topic);
        offsets.push(offset);
        return {data:snapshot(records, offset)};
    }, 0, 30);

    assert.deepEqual(offsets, [0,4,8,12,16,20,24,28]);
    assert.equal(result.entries.length, 30);
    assert.deepEqual(result.entries.map(entry => entry.seq),
        Array.from({length:30}, (_, index) => 40-index));
});

test('adjusts segment offsets when new events arrive during retrieval', async () => {
    let records = Array.from({length:100}, (_, index) => ({seq:100-index, event:1,
        value:0, uptime_ms:index, mv:4000}));
    const offsets = [];
    const result = await fetchLogWindow(async request => {
        const offset = Number(request.topic);
        offsets.push(offset);
        if (offsets.length === 2)
            records = [{seq:101, event:1, value:0, uptime_ms:0, mv:4000}, ...records];
        return {data:snapshot(records, offset)};
    }, 0, 30);

    assert.deepEqual(offsets.slice(0,3), [0,4,5]);
    assert.equal(result.page_offset, 1);
    assert.deepEqual(result.entries.map(entry => entry.seq),
        Array.from({length:30}, (_, index) => 100-index));
});

test('returns only records available in a short final window', async () => {
    const records = Array.from({length:5}, (_, index) => ({seq:5-index, event:1,
        value:0, uptime_ms:index, mv:4000}));
    const result = await fetchLogWindow(async request =>
        ({data:snapshot(records, Number(request.topic))}), 0, 30);

    assert.equal(result.entries.length, 5);
    assert.equal(result.entries.at(-1).seq, 1);
});
