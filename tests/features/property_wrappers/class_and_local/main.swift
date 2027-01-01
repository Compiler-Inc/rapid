let journal = Journal()
let meter = Meter(unit: "km", start: 7, journal: journal)
print(meter.advance(5))
let double: Meter = DoubleMeter(unit: "kg", start: -20, journal: journal)
print(double.advance(6))
double.reading = 3
print(double.reading, meter.unit, double.unit)
print(total(of: [4, 0, -9], journal: journal))
for line in journal.lines {
    print(line)
}
