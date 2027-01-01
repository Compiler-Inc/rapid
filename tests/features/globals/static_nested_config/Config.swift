struct AppearanceConfig {
    static let `default` = AppearanceConfig()

    struct Metrics {
        var width: Int = 2
        var height: Int = 4
    }

    struct ShadowSpec {
        var radius: Int = 6
        var offsetY: Int = 1
    }

    var metrics = Metrics()
    var shadow: ShadowSpec? = ShadowSpec()
}

final class PanelWidget {
    var observedRadius: Int = -1
    var config: AppearanceConfig {
        didSet {
            observedRadius = config.shadow?.radius ?? -1
        }
    }

    init(config: AppearanceConfig = .default) {
        self.config = config
    }
}

func runStaticNestedConfig() -> String {
    let widget = PanelWidget()
    let initialWidth = widget.config.metrics.width
    var updated = AppearanceConfig.default
    updated.shadow = AppearanceConfig.ShadowSpec(radius: 12, offsetY: 3)
    widget.config = updated
    return "\(initialWidth),\(widget.observedRadius)"
}
