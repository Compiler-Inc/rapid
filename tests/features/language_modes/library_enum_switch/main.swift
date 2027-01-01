import Foundation

print(text(.none), text(.long), text(DateFormatter.Style(rawValue: 77)!))
print(order(.orderedAscending), order("a".compare("a")), order(.orderedDescending))
