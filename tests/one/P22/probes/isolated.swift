actor Tank {
    var level = 1
    isolated deinit { level = 0 }
}
@MainActor class Screen {
    var n = 2
    isolated deinit { n = 0 }
}
class Window: Screen {
    var more = 3
}
actor Bucket<Value> {
    isolated deinit {}
}
@MainActor class Plain<Value> {
    deinit {}
}
