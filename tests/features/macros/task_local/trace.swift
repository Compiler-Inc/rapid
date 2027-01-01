enum Trace {
    @TaskLocal static var id = "none"
    @TaskLocal static var depth: Int?
}

struct Context {
    @TaskLocal static var names: [String] = []
}

func shown() -> String { "\(Trace.id) \(Trace.depth ?? -1) \(Context.names)" }

func nested() -> [String] {
    var out = [shown()]
    Trace.$id.withValue("a") {
        out.append(shown())
        Trace.$depth.withValue(2) {
            Context.$names.withValue(["x", "y"]) { out.append(shown()) }
            out.append(shown())
        }
    }
    out.append(shown())
    return out
}

func inTask() async -> String {
    await Trace.$id.withValue("task") {
        await Task { shown() }.value
    }
}
