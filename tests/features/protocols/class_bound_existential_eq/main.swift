let a = Item("a")
let b = Item("b")
let board = Board()
board.entries = [a, b]
board.active = b
print(a.sameAs(a), a.sameAs(b), board.findMatch(), board.isActive(a), board.isActive(b), board.activeMatches(b))
