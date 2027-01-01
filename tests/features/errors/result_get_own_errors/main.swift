import Foundation

func show(_ body: () throws -> Int) {
    do {
        print(try body())
    } catch {
        print(type(of: error), (error as NSError).domain, error is Fault, error is Empty, error is Small)
        if let fault = error as? Fault { print(fault.code, fault.text) }
        if let small = error as? Small, case .count(let count) = small { print(count) }
    }
}

let shared = Shared(5)
show { try value(Result<Int, Fault>.failure(Fault(code: 3, text: "a text that is long enough for the heap"))) }
show { try value(Result<Int, Fault>.success(1)) }
show { try value(Result<Int, Empty>.failure(Empty())) }
show { try value(Result<Int, Small>.failure(.count(12))) }
show { try value(Result<Int, Wrapped<Int>>.failure(Wrapped(value: 6))) }
do {
    print(try value(Result<Int, Shared>.failure(shared)))
} catch {
    print(type(of: error), (error as? Shared) === shared)
}
