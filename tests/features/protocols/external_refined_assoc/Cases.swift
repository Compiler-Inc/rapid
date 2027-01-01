public protocol MyFixedFloat: BinaryFloatingPoint
where Exponent: FixedWidthInteger,
      RawSignificand: FixedWidthInteger { }

@available(macOS 11.0, iOS 14.0, watchOS 14.0, tvOS 7.0, *)
extension Float16: MyFixedFloat { }

extension Float: MyFixedFloat { }
extension Double: MyFixedFloat { }

func describeFixed<T: MyFixedFloat>(_ value: T) -> String {
    "\(Int(value.exponent)):\(value.significandWidth)"
}
