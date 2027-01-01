var mixer = Mixer(label: "left", pitch: 50, range: 12)
print(mixer.label, levels(mixer))
mixer.nudge(by: 4)
print(levels(mixer))
mixer.nudge(by: -40)
print(levels(mixer))
mixer.volume = 77
mixer.tempo = 1000
print(levels(mixer))
var single = Bounded(low: 2, high: 9)
single.wrappedValue = 100
print(single.wrappedValue, single.low, single.high)
