import Foundation

func throwNew(_ code: Int) throws -> Int {
    if code > 0 { throw Problem(domain: "new", code: code) }
    return code
}

func throwShared(_ code: Int) throws -> Int {
    if code > 0 { throw Problem.shared }
    return code
}

func throwGiven(_ problem: Problem) throws -> Int {
    throw problem
}
