import Lib
func text(_ s: State) -> String { switch s { case .idle: return "idle"; case .busy(let n): return "busy \(n)"; @unknown default: return "new" } }
func go() { print(text(current(0)), text(current(1)), text(.busy(3))) }
go()
