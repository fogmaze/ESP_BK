"""Live BK_ESP development-mode smoke test. Requires bleak and an explicit target."""
import argparse
import asyncio
import json
import time

from bleak import BleakClient, BleakScanner

SERVICE = "6e400001-b5a3-f393-e0a9-e50e24dcca9e"
RX = "6e400002-b5a3-f393-e0a9-e50e24dcca9e"
TX = "6e400003-b5a3-f393-e0a9-e50e24dcca9e"


def check(ok, detail):
    if not ok:
        raise RuntimeError(str(detail))


async def exercise(address, interrupt):
    device = await BleakScanner.find_device_by_filter(
        lambda dev, adv: dev.address.lower() == address.lower()
        and adv.local_name == "BK_ESP" and SERVICE in adv.service_uuids,
        timeout=15,
    )
    check(device, "BK_ESP not found at the specified address")
    print("Found BK_ESP with UART service")
    frames = asyncio.Queue()
    buffer = bytearray()

    def notify(_, fragment):
        buffer.extend(fragment)
        while b"\n" in buffer:
            end = buffer.index(10)
            frames.put_nowait(bytes(buffer[:end]))
            del buffer[:end + 1]

    async def receive():
        packet = json.loads(await asyncio.wait_for(frames.get(), 6))
        print(packet)
        return packet

    async with BleakClient(device, timeout=20) as client:
        print("Connected, MTU", client.mtu_size)
        await client.start_notify(TX, notify)

        async def send(index, command, **args):
            payload = json.dumps({"id": index, "cmd": command, **args}).encode() + b"\n"
            for offset in range(0, len(payload), 20):
                await client.write_gatt_char(RX, payload[offset:offset + 20], response=True)
            packet = await receive()
            check(packet.get("id") == index, "Unexpected reply or stale event")
            return packet

        info = (await send(1, "get_info"))["data"]
        ble = info["ble"]
        check(ble["security_mode"] == "development" and ble["authenticated"] is False
              and ble["pairing_required"] is False and ble["bonded"] is False
              and ble["max_connections"] == 1, "Expected unpaired DEV firmware")
        start = time.monotonic()
        check((await send(2, "ping"))["data"]["pong"], "Ping failed")
        print("Ping %.1f ms" % ((time.monotonic() - start) * 1000))
        check((await send(3, "subscribe", topic="state"))["ok"], "Subscription failed")
        initial = await send(4, "get_state")
        check(initial.get("simulated") is True and initial["rev"] == 1
              and initial["data"]["lock"]["state"] == "locked"
              and initial["data"]["keyless"]["state"] == "disabled", "Unexpected initial state")
        battery = await send(5, "get_battery")
        check(battery["simulated"] and battery["data"] == initial["data"]["battery"], "Battery mismatch")
        check((await send(6, "get_logs"))["error"] == "mode_restricted", "Access was not denied")
        reply = await send(7, "unlock")
        check(reply.get("simulated") is True and reply["status"] == "accepted", "Not a simulated operation")
        if interrupt:
            print("Disconnect during simulation")
            return
        lock = initial["data"]["lock"]
        for rev in range(2, 6):
            patch = await receive()
            check(patch["type"] == "state" and patch["simulated"] and patch["rev"] == rev, "Revision gap")
            lock.update(patch["data"]["lock"])
        event = await receive()
        check(event["event"] == "unlock_completed" and event["request_id"] == 7 and event["simulated"],
              "Unexpected completion")
        final = await send(8, "get_state")
        check(final["rev"] == 5 and final["data"]["lock"] == lock
              and lock["state"] == "unlocked" and lock["limit_open"]
              and not lock["motor_running"] and not lock["servo_powered"], "Invalid final state")


async def main(address):
    await exercise(address, interrupt=True)
    await asyncio.sleep(3)
    await exercise(address, interrupt=False)
    print("PASS: BLE UART, reconnect, permissions, simulated unlock and state sync")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("address", help="BLE address of the target BK_ESP")
    asyncio.run(main(parser.parse_args().address))
