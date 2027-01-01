import Foundation

for step in 0..<5 { print(name(step)) }

let first = asError(URLError(.cancelled)), second = generic(URLError(.cancelled))
print(type(of: first as Any) == type(of: second as Any), first is URLError, second is NSError)
print((first as NSError).domain, (first as NSError).code)

do {
    print(try typed(false))
    print(try typed(true))
} catch {
    print("typed", error.code.rawValue)
}

let result = Result<Int, any Error> { throw CocoaError(.coderInvalidValue) }
switch result {
case .success(let n): print(n)
case .failure(let e): print((e as NSError).domain == NSCocoaErrorDomain, (e as? CocoaError)?.code == .coderInvalidValue)
}
print((widened(CocoaError(.fileLocking)) as NSError).code, kept(nil) == nil, kept(URLError(.unknown)) is URLError)
