let drum = Drum(notes: [true, false, true])
let flute = Flute(breath: 7.9, notes: ["a", "sharp", ""])
for line in perform([drum, flute, Drum(notes: [])]) {
    print(line)
}
let solo: any Instrument = flute
print(melody(of: solo), slots(solo, doubled: false))
print(melody(of: drum), solo.notes.count)
