let room = Room()
watch(room)
room.depth = 3
room.visits = 20
room.note("painted")
let lamp = Lamp(level: 6)
room.lamp = lamp
print("again")
watch(room)
lamp.level = 9
room.visits = 50
print(room.brightness, room.visits, room.log)
