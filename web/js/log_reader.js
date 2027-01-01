const LOG_SEGMENT_SIZE = 4;
const MAX_SEGMENT_RETRIES = 3;

function isLogSnapshot(snapshot) {
    return !!snapshot && typeof snapshot.enabled === 'boolean' &&
        Number.isInteger(snapshot.count) && Number.isInteger(snapshot.dropped) &&
        Number.isInteger(snapshot.write_failed) && Number.isInteger(snapshot.latest_seq) &&
        Array.isArray(snapshot.entries) && snapshot.entries.length <= LOG_SEGMENT_SIZE &&
        snapshot.entries.every(item => Number.isInteger(item.seq) && Number.isInteger(item.event) &&
            Number.isInteger(item.value) && Number.isInteger(item.uptime_ms) &&
            Number.isInteger(item.mv));
}

export async function fetchLogWindow(request, offset, limit, initialSnapshot, onProgress = () => {}) {
    if (!Number.isInteger(offset) || offset < 0 || !Number.isInteger(limit) || limit < 1)
        throw Error('事件紀錄範圍無效');

    const entries = [];
    let snapshot;
    let anchorSequence;
    let targetCount;
    let initial = initialSnapshot;
    let retries = 0;

    while (anchorSequence === undefined || entries.length < targetCount) {
        const requestOffset = anchorSequence === undefined ? offset :
            offset + entries.length + snapshot.latest_seq - anchorSequence;
        if (snapshot && requestOffset >= snapshot.count)
            throw Error('事件紀錄在讀取期間已輪替，請重新讀取');

        const response = initial
            ? (initial = null, {data: initialSnapshot})
            : await request({cmd:'log_list', topic:String(requestOffset)});
        const next = response?.data;
        if (!isLogSnapshot(next)) throw Error('裝置回傳的事件紀錄格式錯誤');

        if (anchorSequence === undefined) {
            anchorSequence = next.latest_seq;
            targetCount = Math.min(limit, Math.max(0, next.count - offset));
        } else {
            if (next.latest_seq < anchorSequence)
                throw Error('事件紀錄序號已重設，請重新讀取');
            const expectedOffset = offset + entries.length + next.latest_seq - anchorSequence;
            if (expectedOffset !== requestOffset) {
                if (expectedOffset >= next.count)
                    throw Error('事件紀錄在讀取期間已輪替，請重新讀取');
                snapshot = next;
                if (++retries > MAX_SEGMENT_RETRIES)
                    throw Error('事件紀錄持續更新，請稍後重新讀取');
                continue;
            }
        }

        snapshot = next;
        retries = 0;
        const segment = next.entries.slice(0, Math.min(LOG_SEGMENT_SIZE, targetCount - entries.length));
        if (!segment.length && entries.length < targetCount)
            throw Error('事件紀錄在讀取期間已輪替，請重新讀取');
        entries.push(...segment);
        onProgress(entries.length, targetCount);
    }

    return {
        ...snapshot,
        entries,
        page_offset: offset + snapshot.latest_seq - anchorSequence
    };
}
