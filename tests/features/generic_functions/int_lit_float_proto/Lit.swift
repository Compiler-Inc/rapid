protocol RefinedFloat: FloatingPoint {}
extension Double: RefinedFloat {}

func doubledFloat<T: RefinedFloat>(_ x: T) -> T { x + x }
func doubledBinary<T: BinaryFloatingPoint>(_ x: T) -> T { x + x }

func runIntLitFloat() -> String {
    let a: Double = doubledFloat(3)
    let b: Double = doubledBinary(4)
    return "\(a) \(b)"
}
