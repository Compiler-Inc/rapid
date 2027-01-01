struct Profile: Codable {
    var name: String
    var age: Int?
    var nickname: String?
    var score: Double?
    var verified: Bool?
    var level: Int8 = 5
}

extension Profile {
    var filledCount: Int {
        var count = 0
        if age != nil { count += 1 }
        if nickname != nil { count += 1 }
        if score != nil { count += 1 }
        if verified != nil { count += 1 }
        return count
    }
}
