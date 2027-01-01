import Foundation

func read(_ result: Result<Int, NSError>) throws -> Int {
    return try result.get()
}

func length(_ result: Result<String, NSError>) throws -> Int {
    let text = try result.get()
    return text.count
}

func after(_ name: String, _ result: Result<Int, NSError>) throws -> Int {
    let copy = name + name
    let value = try result.get()
    return copy.count + value
}
