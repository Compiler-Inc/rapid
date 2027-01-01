@testable import Lib

func cases() {
    for way in [Way.up, .down(4)] {
        switch way {
        case .up: print("up")
        case .down(let n): print("down", n)
        }
    }
}
