let all: [Field<[Int]>] = [.empty, .waiting, .filled([1, 2]), .broken(Fault(text: "f"))]
for f in all {
    print(f.content ?? [], f.fault?.text ?? "-", f.isWaiting, f.isShown, f.change { $0.map(String.init).joined() })
}
print(all[2] == .filled([1, 2]), all[2] == .filled([1]), all[0] == all[1], all[3] == .broken(Fault(text: "f")))
