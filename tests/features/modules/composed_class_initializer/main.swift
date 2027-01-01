import Helpers

extension Holder: @retroactive Tagged where Value: BinaryInteger {}
print(make(42, as: Holder<Int>.self).value)
print(make(UInt(43), as: Holder<UInt>.self).value)
