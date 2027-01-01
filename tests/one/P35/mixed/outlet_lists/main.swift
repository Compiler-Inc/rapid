import AppKit

@MainActor func run() {
    let form = Form(frame: .zero)
    print(form.isEmpty())
    form.load(["a", "b", "c"])
    form.owner = Dark()
    print(form.states(), form.texts(), form.first(), form.says(), form.sum(), form.isEmpty())
    form.disable(nil)
    print(form.states())
}
run()
