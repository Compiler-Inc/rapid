func show<L: Lamp>(_ lamp: L) { print(lamp.glow, lamp.brighter().glow, lamp.glow == lamp.brighter().glow, L.self, L.Glow.self) }

show(newest(3))
show(newest("w").brighter())
show(future("tallow"))
show(future(""))
show(Room(name: "hall").lamp)
show(Room[7])
let kept = [newest(1), newest(2).brighter()]
print(kept.count, kept[1].glow == kept[0].brighter().glow, type(of: kept))
