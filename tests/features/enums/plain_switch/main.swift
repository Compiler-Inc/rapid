let all: [Season] = [.spring, .summer, .autumn, .winter]
for season in all {
    print(months(in: season), temperature(season), isCold(season), months(in: next(after: season)))
}
print(months(in: season(warmerThan: 0)))
print(months(in: season(warmerThan: 20)))
print(months(in: season(warmerThan: 40)))
print(next(after: next(after: .autumn)) == .spring)
