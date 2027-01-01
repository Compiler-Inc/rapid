import QuartzCore

let mode: String = kCAAnimationDiscrete
let animation = CAKeyframeAnimation()
animation.calculationMode = mode
print(animation.calculationMode == kCAAnimationDiscrete)
