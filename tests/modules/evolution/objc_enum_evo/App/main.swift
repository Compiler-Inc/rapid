import Lib
func go() { let e = give(1); print(e.rawValue, e == .b, MemoryLayout<OE>.size); switch e { case .a: print("a"); case .b: print("b"); @unknown default: print("?") } }
go()
