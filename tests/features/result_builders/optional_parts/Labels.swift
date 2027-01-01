struct Person {
    var name: String
    var nickname: String?
    var age: Int
}

func tag(for person: Person) -> Tag {
    return makeTag {
        person.name
        if let nickname = person.nickname {
            nickname
            "\(nickname.count)"
        }
        if person.age >= 18 {
            "adult"
        }
        if person.age < 0, person.nickname == nil {
            "unborn"
        }
    }
}
