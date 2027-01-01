class Surface {}
class Board: Surface {}
class Tile: Surface {}
class SpecialTile: Tile {}

protocol TileKind {
    associatedtype Host: Surface
}
extension Tile: TileKind {
    typealias Host = Board
}
protocol TileHost {
    associatedtype Item: TileKind
    func place(item: Item, on host: Item.Host) -> Item.Host
}
extension TileHost where Item: Tile {
    func placeOnBoard(item: Item, board: Board) -> Board {
        return place(item: item, on: board)
    }
}
extension TileHost where Item: SpecialTile {
    func placeSpecialOnBoard(item: Item, board: Board) -> Board {
        return place(item: item, on: board)
    }
}

struct BoardHost: TileHost {
    typealias Item = Tile
    func place(item: Tile, on host: Board) -> Board { return host }
}
struct SpecialBoardHost: TileHost {
    typealias Item = SpecialTile
    func place(item: SpecialTile, on host: Board) -> Board { return host }
}

let placed = BoardHost().placeOnBoard(item: Tile(), board: Board())
let placedSpecial = SpecialBoardHost().placeSpecialOnBoard(item: SpecialTile(), board: Board())
