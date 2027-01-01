enum Input { case start }
enum Result { case changed }

struct Marker {
    static func + (values: [Input], tail: Marker) -> [Result] {
        values.map { _ in .changed }
    }
}

struct Store {
    func accept(_ values: [Result]) { print("result", values.count) }
    func accept(_ values: ArraySlice<Result>) { print("slice", values.count) }

    func run() {
        self.accept([.start] + Marker())
    }
}

Store().run()
