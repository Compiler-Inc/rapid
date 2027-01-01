let board = WideBoard()
board.on(Hall(seats: 4)) { room, doubled in print(room.seats, doubled) }
print(board.log)
let (value, name) = board.pair(7)
print(value, name)
print(type(of: board.same()))
print(Hall(seats: 1).swap("other"))
