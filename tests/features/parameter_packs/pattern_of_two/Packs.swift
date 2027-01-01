func two<A, B>(_ a: A, _ b: B) -> String { "\(a)|\(b)" }
public func texts<each A, each B>(_ a: repeat (each A, each B)) -> [String] { var r: [String] = []; repeat r.append(two((each a).0, (each a).1)); return r }
