import Foundation

func untyped(_ body: @escaping () throws(Problem) -> Int) -> () throws -> Int {
    return body
}

func untyped(url body: @escaping () throws(URLError) -> Int) -> () throws -> Int {
    return body
}
