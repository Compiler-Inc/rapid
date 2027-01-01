final class Model { let name: String; init(_ name: String) { self.name = name } }

struct Card {
    @Boxed var model: Model
    let isLive: Bool
    var made: String { _model.made }
}

struct Sheet {
    @Outside var model: Model
    let isLive: Bool
    var made: String { _model.made }
}
