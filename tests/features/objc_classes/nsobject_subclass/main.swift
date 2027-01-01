import Foundation

var plain: Meter? = Meter(serial: 12, label: "water", reading: 7.25)
var gas: GasMeter? = GasMeter(serial: 40, valves: ["a", "b"])
var blank: Meter? = Meter()
print(run([plain!, gas!, blank!], times: 2))
blank = nil
print("released blank")
print(gas!.isKind(of: Meter.self), plain!.isKind(of: GasMeter.self), gas!.isMember(of: Meter.self))
print(plain!.isEqual(plain), plain!.isEqual(gas), gas!.superclass == Meter.self)
gas = nil
print("released gas")
plain = nil
print("released plain")
