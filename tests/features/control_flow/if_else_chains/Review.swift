func review(_ exam: Exam) -> String {
    let score = total(exam)
    let letter = grade(score)
    if letter == "A" {
        if exam.late {
            return "late but excellent \(score)"
        } else {
            return "excellent \(score)"
        }
    } else if letter == "F" || letter == "invalid" {
        return "failed \(score)"
    }
    return "passed with \(letter) \(score)"
}

func closest(_ a: Double, _ b: Double, to target: Double) -> Double {
    var da = a - target
    var db = b - target
    if da < 0 { da = -da }
    if db < 0 { db = -db }
    if da < db {
        return a
    } else if db < da {
        return b
    } else {
        return target
    }
}
