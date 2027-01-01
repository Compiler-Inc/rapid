import Combine
print(Holder(m: Just(.on(1)), r: Just(.a)) == Holder(m: Just(.on(1)), r: Just(.a)), Holder(m: Just(.on(1)), r: Just(.a)) == Holder(m: Just(.off), r: Just(.a)))
print("\(Tag.a) \(Tag.b) \(Mode.on(2)) \(Mode.off)", Set([Mode.on(1), .on(1), .off]).count)
