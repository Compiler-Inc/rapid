@globalActor actor Work { static let shared = Work() }

func isShared<A: GlobalActor>(_ type: A.Type) -> Bool {
    return type.shared === type.shared
}

func workIsShared() -> Bool { return isShared(Work.self) }
