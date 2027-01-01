print(halfMagnitude(Double(-10.0), two: 2.0))
print(halfMagnitude(Float(-8.0), two: 2.0))
print(ratio(Double(-12.0), Double(3.0)))
print(ratio(Float(-6.0), Float(2.0)))
if #available(macOS 11.0, *) {
    print(halfMagnitude(Float16(-6.0), two: 2.0))
    print(ratio(Float16(-8.0), Float16(2.0)))
}
