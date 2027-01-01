final class UndoStack {
    private let canvas: Canvas
    private var done: [Command] = []
    private var undone: [Command] = []
    let limit: Int
    var onChange: ((String, Int) -> Void)?

    init(canvas: Canvas, limit: Int = 3) {
        self.canvas = canvas
        self.limit = limit
    }

    func perform(_ command: Command) {
        command.apply(to: canvas)
        done.append(command)
        undone.removeAll()
        if done.count > limit {
            let dropped = done.removeFirst()
            onChange?("forget " + dropped.title, done.count)
        }
        onChange?("do " + command.title, done.count)
    }

    @discardableResult
    func undo() -> Bool {
        guard let command = done.popLast() else { return false }
        command.revert(on: canvas)
        undone.append(command)
        onChange?("undo " + command.title, done.count)
        return true
    }

    @discardableResult
    func redo() -> Bool {
        guard let command = undone.popLast() else { return false }
        command.apply(to: canvas)
        done.append(command)
        onChange?("redo " + command.title, done.count)
        return true
    }
}
