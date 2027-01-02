const uuid = n => `6e40000${n}-b5a3-f393-e0a9-e50e24dcca9e`;
export const SERVICE = uuid(1), RX = uuid(2), TX = uuid(3);
export const OWNER_SERVICE = '6e400101-b5a3-f393-e0a9-e50e24dcca9e';
const OWNER_STATUS = '6e400102-b5a3-f393-e0a9-e50e24dcca9e';
const OWNER_ACTION = '6e400103-b5a3-f393-e0a9-e50e24dcca9e';

export class BluetoothLink {
    async open(onBytes, onDisconnect, onProgress = () => {}) {
        if (!window.isSecureContext || !navigator.bluetooth) {
            throw Error('請在支援 Web Bluetooth 的瀏覽器使用 HTTPS 或 localhost。');
        }
        const bluetooth = navigator.bluetooth;
        this.phase = '等待裝置掃描選單（requestDevice）';
        onProgress(this.phase);
        const device = await this.selectDevice(bluetooth);
        this.device = device;
        this.onBytes = onBytes;
        this.phase = `已選取 ${device.name || '裝置'}，正在建立 GATT 連線`;
        onProgress(this.phase);
        this.lost = () => onDisconnect(`已選取裝置後連線中斷（${this.phase}）`);
        device.addEventListener('gattserverdisconnected', this.lost);
        const server = await device.gatt.connect();
        this.phase = 'GATT 已連線，正在讀取擁有者服務';
        onProgress(this.phase);
        const ownerService = await server.getPrimaryService(OWNER_SERVICE);
        this.ownerStatusCharacteristic = await ownerService.getCharacteristic(OWNER_STATUS);
        this.ownerActionCharacteristic = await ownerService.getCharacteristic(OWNER_ACTION);
        this.ownerStatus = await this.readOwnerStatus();
        this.phase = '已讀取綁定狀態';
        onProgress(this.phase);
        if (this.ownerStatus.bound) {
            if (!this.ownerStatus.owner) throw Error('此手機不是已綁定的擁有者');
            this.phase = '正在驗證擁有者連線';
            onProgress(this.phase);
            this.ownerStatus = await this.waitForOwner(true);
            this.phase = '正在啟用管理資料通知';
            onProgress(this.phase);
            await this.enableProtocol(onBytes);
            this.phase = '管理資料通知已啟用';
        } else {
            this.phase = '未綁定設備已連線';
        }
        onProgress(this.phase);
        return device.name;
    }

    async selectDevice(bluetooth) {
        this.selectionMethod = 'requestDevice';
        return bluetooth.requestDevice({
            filters: [{ services: [SERVICE] }],
            optionalServices: [SERVICE, OWNER_SERVICE]
        });
    }

    async readOwnerStatus() {
        const value = await this.ownerStatusCharacteristic.readValue();
        if (value.byteLength < 4) throw Error('裝置回傳的綁定狀態格式錯誤');
        return {
            bound: !!value.getUint8(0),
            owner: !!value.getUint8(1),
            encrypted: !!value.getUint8(2),
            pairing: !!value.getUint8(3)
        };
    }

    async waitForOwner(expectBound) {
        const deadline = Date.now() + 30000;
        let last = this.ownerStatus;
        while (Date.now() < deadline) {
            if (this.closed) throw Error('連線已中斷');
            last = await this.readOwnerStatus();
            if (last.bound === expectBound && (!expectBound || (last.owner && last.encrypted)))
                return last;
            await new Promise(resolve => setTimeout(resolve, 300));
        }
        throw Error(expectBound ? '配對逾時，尚未完成綁定' : '取消綁定逾時');
    }

    async enableProtocol(onBytes) {
        if (this.authorized) return;
        const server = this.device.gatt.connected
            ? this.device.gatt
            : await this.device.gatt.connect();
        const service = await server.getPrimaryService(SERVICE);
        this.rx = await service.getCharacteristic(RX);
        this.tx = await service.getCharacteristic(TX);
        this.changed = e => {
            const { buffer, byteOffset, byteLength } = e.target.value;
            onBytes(new Uint8Array(buffer, byteOffset, byteLength));
        };
        this.tx.addEventListener('characteristicvaluechanged', this.changed);
        await this.tx.startNotifications();
        this.authorized = true;
    }

    async bindOwner(onBytes) {
        if (this.ownerStatus.bound) throw Error('此裝置已綁定');
        await this.ownerActionCharacteristic.writeValueWithResponse(Uint8Array.of(1));
        this.ownerStatus = await this.waitForOwner(true);
        await this.enableProtocol(onBytes || this.onBytes);
        return this.ownerStatus;
    }

    async unbindOwner() {
        if (!this.ownerStatus.bound || !this.ownerStatus.owner || !this.ownerStatus.encrypted)
            throw Error('只有已配對的擁有者可以取消綁定');
        await this.ownerActionCharacteristic.writeValueWithResponse(Uint8Array.of(2));
    }

    async write(bytes) {
        // A 20-byte value fits even when the negotiated ATT MTU is only 23.
        for (let i = 0; i < bytes.length; i += 20) {
            if (this.closed) throw Error('連線已中斷');
            await this.rx.writeValueWithResponse(bytes.subarray(i, i + 20));
        }
    }

    close() {
        this.closed = true;
        this.authorized = false;
        this.tx?.removeEventListener('characteristicvaluechanged', this.changed);
        this.device?.removeEventListener('gattserverdisconnected', this.lost);
        this.device?.gatt.disconnect();
    }
}
