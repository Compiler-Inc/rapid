print(squares(6))
for limit in [9, 3] {
    do {
        print(try limited(5, limit))
    } catch let stop as StopError {
        print("stop", stop.at)
    }
}
print(runs(failingAt: 1), runs(failingAt: 2), runs(failingAt: 3), separator: ", ")
print((try? total(["4", "-9", "30"])) ?? -1, (try? total(["4", "nine"])) ?? -1)
var seen = 0
twice { seen += 7 }
print(seen)
