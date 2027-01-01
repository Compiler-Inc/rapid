import Foundation

let trips = [
    Trip(city: "Paris", days: 3, guide: Guide(name: "Ana", years: 9), stops: [Stop(place: "Tower", minutes: 45)]),
    Trip(city: "Rome", days: 6, guide: nil, stops: [Stop(place: "Forum", minutes: 20), Stop(place: "Wall", minutes: 120)]),
    Trip(city: "Oslo", days: 5, guide: Guide(name: "Per", years: 2), stops: []),
]
for t in trips {
    print(t.city, try longOnes(4...6).evaluate(t), try withGuide.evaluate(t), try busy.evaluate(t), try odd.evaluate(t),
          try starts.evaluate(t), try cost.evaluate(t), try kind.evaluate(t))
}
