public enum Error: Swift.Error {
    case bad(Int)
}

public protocol RefinedError: Swift.Error {
    var tag: String { get }
}

public struct Note: RefinedError {
    public let tag: String
}

func asAny(_ e: Error) -> any Swift.Error { e }
func asOptional(_ e: Error) -> (any Swift.Error)? { e }
func asList(_ e: Error) -> [any Swift.Error] { [e] }
func asResult(_ e: Error) -> Result<Int, any Swift.Error> { .failure(e) }
func take(_ e: any Swift.Error) -> String { String(describing: e) }
func refine(_ e: any RefinedError) -> any Swift.Error { e }

print(take(asAny(.bad(1))))
print(asOptional(.bad(2)) != nil)
print(asList(.bad(3)).count)
switch asResult(.bad(4)) {
case .success: print("ok")
case .failure(let e): print(take(e))
}
print(take(refine(Note(tag: "ok"))))
