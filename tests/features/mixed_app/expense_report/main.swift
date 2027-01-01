import SwiftUI
#if canImport(UIKit)
import UIKit
#else
import AppKit
#endif

@MainActor
func fitted<V: View>(_ view: V) -> String {
    #if canImport(UIKit)
    let size = UIHostingController(rootView: view).sizeThatFits(in: CGSize(width: 5000, height: 5000))
    #else
    let size = NSHostingView(rootView: view).fittingSize
    #endif
    return "\(Double(size.width)) x \(Double(size.height))"
}

// Top-level code belongs to the main actor in language mode 6 only.
@MainActor
func run() throws {
    let storage = MemoryStorage()
    let file = ExpenseFile(storage: storage, name: "march")
    do {
        _ = try file.load()
    } catch {
        print(error.localizedDescription, error as? ExpenseFileError == .missing("march"))
    }
    try file.append(Expense(title: "train", cents: 4250, category: .travel, paidBy: .card(last: "0042", fee: 50)))
    try file.append(Expense(title: "soup", cents: 895, category: .food, paidBy: .cash))
    try file.append(Expense(title: "refund", cents: -250, category: .travel, paidBy: .cash))
    try file.append(Expense(title: "saw", cents: 12_000, category: .tools, paidBy: .card(last: "7", fee: 0.5)))
    do {
        try file.append(Expense(title: "boat", cents: 2_000_000, category: .travel, paidBy: .cash))
    } catch let error as ExpenseFileError {
        print(error.localizedDescription)
    }
    let expenses = try file.load()
    print(expenses.count, expenses[0].paidBy == .card(last: "0042", fee: 50), expenses[2].cents)
    print(String(decoding: try storage.read("march"), as: UTF8.self))
    let summary = totals(of: expenses)
    print(summary.map(\.text))
    print(fitted(ReportView(totals: Array(summary.prefix(2)), unit: 0.1)))
    print(fitted(ReportView(totals: [], unit: 1).frame(width: 9, height: 9)))
}

try MainActor.assumeIsolated { try run() }
