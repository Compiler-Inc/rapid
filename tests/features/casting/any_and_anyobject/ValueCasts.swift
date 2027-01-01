func name(_ value: Any) -> String {
    switch value {
    case let number as Int: return "Int \(number)"
    case let number as Double: return "Double \(number)"
    case let text as String: return "String \(text)"
    case let flag as Bool: return "Bool \(flag)"
    case let size as Size: return "Size \(size.width) \(size.height)"
    case let token as Token: return "Token \(token.id)"
    case let mood as Mood: return moodName(mood)
    case let list as [Int]: return "list \(list.count)"
    case let pair as (Int, String): return "pair \(pair.0) \(pair.1)"
    default: return "other"
    }
}

func tokenID(_ object: AnyObject) -> Int {
    if let token = object as? Token {
        return token.id
    }
    return -1
}

func sameObject(_ left: Any, _ right: AnyObject) -> Bool {
    guard let token = left as? Token else { return false }
    return token === right
}

func moodName(_ mood: Mood) -> String {
    switch mood {
    case .calm: return "calm"
    case .angry(let level): return "angry \(level)"
    }
}
