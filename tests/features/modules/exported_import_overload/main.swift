import ModCore
import ModBridge

let t = Transport()
print(t.send(BasePacket(7)))
print(t.send(AltPacket("ok")))
