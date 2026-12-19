const uuid = n => `6e40000${n}-b5a3-f393-e0a9-e50e24dcca9e`;
export const SERVICE = uuid(1), RX = uuid(2), TX = uuid(3);

export class BluetoothLink {
    async open(onBytes, onDisconnect) {
        if (!window.isSecureContext || !navigator.bluetooth) {
            throw Error('請在支援 Web Bluetooth 的瀏覽器使用 HTTPS 或 localhost，或先試用離線預覽。');
        }
        const device = await navigator.bluetooth.requestDevice({
            filters: [{ namePrefix: 'BK_ESP', services: [SERVICE] }]
        });
        this.device = device;
        this.lost = onDisconnect;
        device.addEventListener('gattserverdisconnected', this.lost);
        const server = await device.gatt.connect();
        const service = await server.getPrimaryService(SERVICE);
        this.rx = await service.getCharacteristic(RX);
        this.tx = await service.getCharacteristic(TX);
        this.changed = e => {
            const { buffer, byteOffset, byteLength } = e.target.value;
            onBytes(new Uint8Array(buffer, byteOffset, byteLength));
        };
        this.tx.addEventListener('characteristicvaluechanged', this.changed);
        await this.tx.startNotifications();
        return device.name;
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
        this.tx?.removeEventListener('characteristicvaluechanged', this.changed);
        this.device?.removeEventListener('gattserverdisconnected', this.lost);
        this.device?.gatt.disconnect();
    }
}
