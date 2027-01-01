protocol Marker {}
protocol Coded: Marker, RawRepresentable where RawValue == Int {}
