import Foundation

struct ModifyBoom: Error {}

protocol NamedOp {
    var name: String? { get set }
}
extension Operation: NamedOp {}

protocol ProgressLike {
    var totalUnitCount: Int64 { get set }
    var localizedDescription: String! { get set }
}
extension Progress: ProgressLike {}

func setAndThrow(_ s: inout String!) throws {
    s = (s ?? "") + "!"
    throw ModifyBoom()
}

func updateName<T: NamedOp>(_ x: inout T, _ value: String?) {
    x.name = value
}

func bumpTotal<T: ProgressLike>(_ x: inout T, _ delta: Int64) {
    x.totalUnitCount += delta
}

func updateDescThrowing<T: ProgressLike>(_ x: inout T) throws {
    try setAndThrow(&x.localizedDescription)
}
