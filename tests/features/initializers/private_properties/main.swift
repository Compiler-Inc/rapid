private extension Int { var mark: String { "main \(self)" } }

print(Board().sum, Board(cells: [10]).sum, Board.inside().map(\.sum))
print(Half(n: 4).sum, Half.inside().sum)
print(Mixed.inside().map(\.sum))
print(Shared(b: 5).sum, sharedHere().map(\.sum))
print(Notes().all, "|", Notes(count: 2).all, "|", Notes(count: 3, name: "x").all, "|", Notes(name: "y").all)
print(2.mark, markInShapes())
