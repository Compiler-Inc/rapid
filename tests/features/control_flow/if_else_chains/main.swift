for points in [95, 90, 89, 75, 60, 49, 0, -3] {
    print(points, grade(points))
}
print(review(Exam(points: 88, bonus: 5, late: false)))
print(review(Exam(points: 104, bonus: 5, late: true)))
print(review(Exam(points: 88, bonus: 5, late: true)))
print(review(Exam(points: 52, bonus: -7, late: false)))
print(review(Exam(points: 3, bonus: -7, late: true)))
print(total(Exam(points: 10, bonus: 0, late: false)))
print(closest(1.5, 9.25, to: 4), closest(-20, 9.25, to: 4), closest(2, 6, to: 4))
