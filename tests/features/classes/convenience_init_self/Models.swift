/// Dynamic Self inside a non-final class convenience init used in Optionals, tuples, arrays, and weak captures.
class Hook {
    var onChange: (() -> Void)?
    func fire() { onChange?() }
}

class Holder {
    let hook = Hook()
}

class BaseItem {
    let holder: Holder
    var count: Int = 0

    required init(holder: Holder) {
        self.holder = holder
    }

    func bump() {
        count += 1
    }
}

class SubItem: BaseItem {
    let tag: Int

    required init(holder: Holder) {
        self.tag = 0
        super.init(holder: holder)
    }

    convenience init(tag: Int, holder: Holder, includeSelf: Bool) {
        self.init(holder: holder)
        holder.hook.onChange = { [weak self] in
            self?.bump()
        }

        let optSelf: Self? = self
        let optBase: BaseItem? = optSelf
        let optOpt: Self?? = self
        let optPair: (Self, Int)? = (self, tag)
        weak var weakRef = self
        let chosen: Self? = includeSelf ? self : nil
        let alias = self
        let aliasClosure: () -> Void = { [weak alias] in
            alias?.bump()
        }
        let items: [Self] = [self]

        if optBase != nil, let nested = optOpt, nested != nil, let pair = optPair, pair.1 == tag,
           weakRef != nil, items.count == 1
        {
            aliasClosure()
        }
        if chosen != nil {
            bump()
        }
    }

    convenience init?(maybeTag: Int, holder: Holder) {
        if maybeTag < 0 { return nil }
        self.init(holder: holder)
        let selected: Self? = maybeTag > 0 ? self : nil
        if selected != nil {
            holder.hook.onChange = { [weak self] in
                self?.bump()
            }
        }
    }
}

class GenericBox<T> {
    var value: T
    var hits: Int = 0

    init(value: T) {
        self.value = value
    }

    convenience init(value: T, hook: Hook) {
        self.init(value: value)
        hook.onChange = { [weak self] in
            self?.hits += 1
        }
    }
}
