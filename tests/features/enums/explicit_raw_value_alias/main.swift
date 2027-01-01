let m = Mode.loud
let t = Tone.low
let dict = ["mode": m.rawValue, "tone": t.rawValue, "name": "ok"]
print(String(template: "{name}:{mode}:{tone}", values: dict))
print(Mode(rawValue: "quiet") == .quiet, Mode(rawValue: "other") == nil)
print(Tone(rawValue: "high") == .high, Tone(rawValue: "other") == nil)
