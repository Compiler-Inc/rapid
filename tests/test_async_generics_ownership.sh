#!/usr/bin/env bash
# Focused regression checks for:
# 1. Final class dynamic Self conversion in closure result positions.
# 2. Rethrows methods authorized by an enclosing @rethrows protocol bound.
# 3. Extension where Self: SendableMetatype satisfaction.
# 4. Generic static method default arguments specializing enclosing parameters.
# 5. nonisolated(unsafe) local/captured values returned as sending.
# 6. Implicit Sendable synthesis for nested enums using enclosing where bounds.
# 7. Cross-module package protocol conformances not hiding public members.
# 8. Noncopyable multi-payload enum destruction, borrowing, and nested switch.
set -euo pipefail

RAPIDC=${RAPIDC:-$(pwd)/rapid}
IMAGE=${IMAGE:-$HOME/.cache/rapid/sdk-macos-format6.img}
SDK=$(xcrun --show-sdk-path)
TMP=$(mktemp -d /private/tmp/rapid-reg.XXXXXX)
trap 'rm -rf "$TMP"' EXIT

mkdir -p "$TMP/bin" "$TMP/mods"
cp "$RAPIDC" "$TMP/bin/rapid"
unset TABLE SDK_TABLE
BIN="$TMP/bin/rapid"

check_ok() {
  local name=$1 file=$2
  shift 2
  "$BIN" -c "$file" -o "$TMP/$name.o" -sdk "$SDK" -target arm64-apple-macosx12.0 \
    -swift-version 6 --sdk-image "$IMAGE" --one=only --one-open=all \
    --one-report="$TMP/$name.tsv" "$@" >"$TMP/$name.out" 2>"$TMP/$name.err"
  grep -q $'\tfile\twritten\t' "$TMP/$name.tsv" || {
    echo "FAIL $name (not written):" >&2
    cat "$TMP/$name.tsv" >&2
    exit 1
  }
  echo "PASS $name"
}

check_reject() {
  local name=$1 file=$2
  shift 2
  if "$BIN" -c "$file" -o "$TMP/$name.o" -sdk "$SDK" -target arm64-apple-macosx12.0 \
    -swift-version 6 --sdk-image "$IMAGE" --one=only --one-open=all \
    --one-report="$TMP/$name.tsv" "$@" >"$TMP/$name.out" 2>"$TMP/$name.err"; then
    echo "FAIL $name (expected refusal)" >&2
    exit 1
  fi
  echo "PASS $name (rejected as expected)"
}

# 1. Final class dynamic Self in closure result position.
cat <<'EOF' > "$TMP/final_self.swift"
public final class Builder {
  public var items: [Int] = []
  public func add(_ x: Int) -> Self { items.append(x); return self }
  public func addAll(_ xs: [Int]) -> Self { xs.reduce(self) { $0.add($1) } }
}
EOF
check_ok final_self "$TMP/final_self.swift"

# 2. Rethrows method authorized by enclosing @rethrows protocol conformance,
#    while direct throw remains rejected.
cat <<'EOF' > "$TMP/rethrows_ok.swift"
@available(macOS 15.0, *)
struct Holder<Base: AsyncSequence & Sendable> where Base.Element: Sendable {
  struct Storage: Sendable {
    func next(isolation: isolated (any Actor)? = #isolation) async throws(Base.Failure) -> Base.Element? {
      nil
    }
  }
  struct Iterator: AsyncIteratorProtocol {
    let storage: Storage
    mutating func next() async rethrows -> Base.Element? {
      try await storage.next(isolation: nil)
    }
  }
}
EOF
check_ok rethrows_ok "$TMP/rethrows_ok.swift"

cat <<'EOF' > "$TMP/rethrows_bad.swift"
struct Boom: Error {}
@available(macOS 15.0, *)
struct BadHolder<Base: AsyncSequence>: AsyncIteratorProtocol {
  mutating func next() async rethrows -> Base.Element? {
    throw Boom()
  }
}
EOF
check_reject rethrows_bad "$TMP/rethrows_bad.swift"

# 3. Extension where Self: SendableMetatype.
cat <<'EOF' > "$TMP/sendable_meta.swift"
@available(macOS 26.0, *)
struct Wrapper<Base: AsyncSequence>: Sendable
where Base.Element: Sendable, Base: SendableMetatype, Base.AsyncIterator: SendableMetatype {}
@available(macOS 26.0, *)
extension AsyncSequence where Element: Sendable, Self: SendableMetatype, AsyncIterator: SendableMetatype {
  func wrap() -> Wrapper<Self> { Wrapper<Self>() }
}
EOF
check_ok sendable_meta "$TMP/sendable_meta.swift"

# 4. Generic static method default specializing enclosing generic parameter.
cat <<'EOF' > "$TMP/static_default.swift"
public struct Channel<Element, Failure: Error>: ~Copyable {
  public static func make(
    of elementType: Element.Type = Element.self,
    throwing failureType: Failure.Type = Never.self
  ) -> Int { 0 }
}
EOF
check_ok static_default "$TMP/static_default.swift"

# 5. nonisolated(unsafe) local and captured values returned as sending.
cat <<'EOF' > "$TMP/unsafe_sending.swift"
@available(macOS 15.0, *)
struct Box<T> {
  var wrapped: T?
  consuming func take() -> sending T {
    nonisolated(unsafe) let value = self.wrapped.take()!
    return value
  }
}
@available(macOS 15.0, *)
struct Factory<T> {
  let make: () -> T
  func closure() -> @Sendable () -> sending T {
    nonisolated(unsafe) let item = make()
    return { item }
  }
}
EOF
check_ok unsafe_sending "$TMP/unsafe_sending.swift"

# 6. Nested enum inheriting enclosing generic where Element: Sendable.
cat <<'EOF' > "$TMP/nested_sendable.swift"
public struct Outer<Base: AsyncSequence>: Sendable where Base: Sendable, Base.Element: Sendable {
  enum Either {
    case element(Base.Element)
    case terminal
  }
  func check<T: Sendable>(_ value: T) {}
  func f(_ b: Base) {
    check([Either.terminal])
    check(b.map { Either.element($0) })
  }
}
EOF
check_ok nested_sendable "$TMP/nested_sendable.swift"

# 7. Cross-module package protocol conformance does not hide public members.
cat <<'EOF' > "$TMP/pkg_u.swift"
package protocol InternalMarker {}
EOF
cat <<'EOF' > "$TMP/pkg_b.swift"
import PkgU
public struct PubSet<Element> where Element: Hashable {
  public var xs: [Element] = []
  public init() {}
  public mutating func removeFirst() -> Element { xs.removeFirst() }
  public func ping() -> Int { 1 }
}
extension PubSet: RandomAccessCollection {
  public var startIndex: Int { 0 }
  public var endIndex: Int { xs.count }
  public subscript(i: Int) -> Element { xs[i] }
}
extension PubSet: InternalMarker {}
EOF
cat <<'EOF' > "$TMP/pkg_c.swift"
import PkgB
func needCollection<T: Collection>(_ x: T) {}
func use(_ s: inout PubSet<Int>) -> Int {
  needCollection(s)
  return s.ping() + s.removeFirst()
}
EOF
check_ok pkg_u "$TMP/pkg_u.swift" -module-name PkgU -package-name pkg \
  --emit-module-image "$TMP/mods/PkgU.swiftmodule"
check_ok pkg_b "$TMP/pkg_b.swift" -module-name PkgB -package-name pkg \
  -I "$TMP/mods" --module-image "$TMP/mods/PkgU.swiftmodule" \
  --emit-module-image "$TMP/mods/PkgB.swiftmodule"
check_ok pkg_c "$TMP/pkg_c.swift" -module-name PkgC \
  -I "$TMP/mods" --module-image "$TMP/mods/PkgU.swiftmodule" \
  --module-image "$TMP/mods/PkgB.swiftmodule"

# 8. Noncopyable multi-payload enum destroy, borrow, and nested Optional consume switch.
cat <<'EOF' > "$TMP/nc_enum.swift"
enum Action<T>: ~Copyable {
  case one(T)
  case two(T, Int)
  case empty
}
enum FixedAction: ~Copyable {
  case call(() -> Void)
  case fail(() -> Void, any Error)
}
func consumeNested<T>(_ a: consuming Action<T>?) -> Int {
  switch consume a {
  case .one: return 1
  case .two(_, let n): return n
  case .empty: return 0
  case .none: return -1
  }
}
func borrowMulti<T>(_ a: borrowing Action<T>) -> Int {
  switch a {
  case .one: return 1
  case .two(_, let n): return n
  case .empty: return 0
  }
}
func consumeFixed(_ a: consuming FixedAction) -> Int {
  switch a {
  case .call: return 1
  case .fail: return 2
  }
}
EOF
check_ok nc_enum "$TMP/nc_enum.swift"

echo "ALL 8 REGRESSION GROUPS PASSED"
