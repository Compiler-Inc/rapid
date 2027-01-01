import Foundation

func leave(_ code: Int32) -> Never {
    print("leaving")
    exit(code)
}

func checked(_ n: Int) -> Int {
    guard n > 0 else {
        print("not above zero")
        exit(0)
    }
    if n > 100 { abort() }
    return n * 2
}

func last(_ n: Int) -> String {
    switch n {
    case 0: "none"
    case 1: "one"
    default: exit(Int32(n))
    }
}
