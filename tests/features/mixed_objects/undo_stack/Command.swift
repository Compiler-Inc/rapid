final class Canvas {
    var text = ""
    var zoom = 1.5
}

class Command {
    var title: String { "command" }
    func apply(to canvas: Canvas) {}
    func revert(on canvas: Canvas) {}
}

final class AppendCommand: Command {
    let piece: String

    init(_ piece: String) {
        self.piece = piece
    }

    override var title: String { "append \(piece)" }

    override func apply(to canvas: Canvas) {
        canvas.text += piece
    }

    override func revert(on canvas: Canvas) {
        canvas.text.removeLast(piece.count)
    }
}

final class ZoomCommand: Command {
    let zoom: Double
    private var previous: Double?

    init(zoom: Double) {
        self.zoom = zoom
    }

    override var title: String { "zoom \(previous ?? -1)" }

    override func apply(to canvas: Canvas) {
        previous = canvas.zoom
        canvas.zoom = zoom
    }

    override func revert(on canvas: Canvas) {
        if let previous {
            canvas.zoom = previous
        }
    }
}
