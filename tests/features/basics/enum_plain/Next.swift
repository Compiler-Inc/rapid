func next(_ light: Light) -> Light {
    switch light {
    case .red: return .green
    case .amber: return .red
    case .green: return .amber
    }
}

func seconds(_ light: Light) -> Int {
    switch light {
    case .red: return 45
    case .amber: return 4
    case .green: return 30
    }
}
