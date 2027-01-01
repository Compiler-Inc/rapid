import Foundation

enum ExpenseCategory: String, Codable, CaseIterable, Comparable {
    case food
    case travel
    case tools

    static func < (left: ExpenseCategory, right: ExpenseCategory) -> Bool {
        return left.rawValue < right.rawValue
    }
}

struct Expense: Codable, Equatable {
    var title: String
    var cents: Int
    var category: ExpenseCategory
    var paidBy: Payment

    enum Payment: Codable, Equatable {
        case cash
        case card(last: String, fee: Double)
    }

    var fullCents: Double {
        switch paidBy {
        case .cash:
            return Double(cents)
        case .card(_, let fee):
            return Double(cents) + fee
        }
    }
}
