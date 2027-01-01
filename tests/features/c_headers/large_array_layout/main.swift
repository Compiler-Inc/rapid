import Records
var packet = Packet()
packet.body.count = 17
packet.tail = 42
print(MemoryLayout<Packet>.size, MemoryLayout<Packet>.alignment, read_count(&packet.body), packet.tail)
