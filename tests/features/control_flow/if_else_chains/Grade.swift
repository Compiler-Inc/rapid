struct Exam {
    let points: Int
    let bonus: Int8
    let late: Bool
}

func grade(_ points: Int) -> String {
    if points >= 90 {
        return "A"
    } else if points >= 75 {
        return "B"
    } else if points >= 50 {
        return "C"
    } else if points < 0 {
        return "invalid"
    } else {
        return "F"
    }
}

func total(_ exam: Exam) -> Int {
    var sum = exam.points
    if exam.late {
        sum -= 12
    }
    if exam.bonus > 0 && !exam.late {
        sum += Int(exam.bonus)
    } else if exam.bonus < 0 {
        sum += Int(exam.bonus) * 2
    }
    return sum
}
