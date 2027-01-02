protocol BaseP {}
protocol SubP: BaseP {}
class Base {
    func walk(_ node: some BaseP) -> Int { 1 }
}
class Sub: Base {
    func walk(_ node: some SubP) -> Int { 2 }
}
struct OnlyBase: BaseP {}
struct Both: SubP {}
let sub = Sub()
print(sub.walk(OnlyBase()))
print(sub.walk(Both()))
