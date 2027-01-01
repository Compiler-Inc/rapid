import Foundation

struct Trip: Sendable {
    var city: String
    var days: Int
    var guide: Guide?
    var stops: [Stop]
}
struct Guide: Sendable { var name: String; var years: Int }
struct Stop: Sendable { var place: String; var minutes: Int }

func longOnes(_ days: ClosedRange<Int>) -> Predicate<Trip> {
    #Predicate { days.contains($0.days) }
}

let withGuide = #Predicate<Trip> { trip in
    if let guide = trip.guide {
        return guide.years > 5
    } else {
        return false
    }
}

let busy = #Predicate<Trip> { trip in
    trip.stops.contains { $0.minutes > 30 } && trip.stops.allSatisfy { $0.minutes < 100 }
}

let odd = #Predicate<Trip> { $0.days % 2 == 1 }
let starts = #Predicate<Trip> { $0.city.starts(with: "P") || $0.city.localizedStandardContains("ROM") }
let cost = #Expression<Trip, Int> { trip in trip.days * 100 + trip.stops.count }
let kind = #Expression<Trip, String> { trip in trip.days > 3 ? "long" : "short" }
