import Values
public protocol Label: Encodable {}
protocol Piece: Label {}
extension Space.Value: Piece {}
