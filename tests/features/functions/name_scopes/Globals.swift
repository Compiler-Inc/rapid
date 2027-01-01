let size = 1
let kind = "global"
let run: @Sendable () -> String = { "global" }

func tag() -> String { return "global" }
func pick(_ value: Int) -> String { return "global \(value)" }
func pair(_ value: Int) -> Any { return "global" }

struct Thing {
    var text = "type"
}
