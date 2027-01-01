import SwiftUI

struct CategoryTotal: Identifiable {
    let category: ExpenseCategory
    let cents: Double
    var id: String { category.rawValue }
    var text: String { String(format: "%@ %.2f", category.rawValue, cents / 100) }
}

func totals(of expenses: [Expense]) -> [CategoryTotal] {
    return Dictionary(grouping: expenses, by: \.category)
        .map { CategoryTotal(category: $0.key, cents: $0.value.reduce(0) { $0 + $1.fullCents }) }
        .sorted { $0.category < $1.category }
}

struct ReportView: View {
    let totals: [CategoryTotal]
    var unit: CGFloat = 0.01

    var body: some View {
        HStack(alignment: .bottom, spacing: 5) {
            ForEach(totals) { total in
                Color.purple.frame(width: 15, height: CGFloat(total.cents) * unit)
            }
        }
        .padding(.top, 8)
    }
}
