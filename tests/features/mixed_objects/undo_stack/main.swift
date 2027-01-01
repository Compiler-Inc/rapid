let canvas = Canvas()
let stack = UndoStack(canvas: canvas)
func show(_ canvas: Canvas) { print("[\(canvas.text)] \(canvas.zoom)") }
stack.onChange = { print($0, $1) }
stack.perform(AppendCommand("red "))
stack.perform(ZoomCommand(zoom: 4))
stack.perform(AppendCommand("green"))
show(canvas)
print(stack.undo(), stack.undo())
show(canvas)
stack.redo()
show(canvas)
stack.perform(AppendCommand("blue"))
stack.perform(ZoomCommand(zoom: -0.5))
print(stack.redo())
show(canvas)
while stack.undo() {}
show(canvas)
