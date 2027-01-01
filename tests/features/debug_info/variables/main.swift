var p = Point(x: 1, y: 2)
print(p.move(by: 3), p.x, p.y)
for s in [Shape.circle(1), .rect(w: 2, h: 3), .empty] { print(s.area) }
func nodes() {
    let first = Node(id: 1, next: Node(id: 2, next: nil))
    print(first.count(), first.next?.back?.id ?? 0)
}
nodes()
for n in 1...3 { do { print(try risky(n)) } catch let e as Failure { print("failed", e.code) } catch { print(error) } }
print(hidden(3))
var limit = 20
print(total(["ab": [1, 2]], &limit), limit)
let next = counter(from: 5)
print(next(), next())
