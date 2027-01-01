#define TRANSFER __attribute__((swift_attr("@Sendable")))
typedef int (* TRANSFER Callback)(int x);
static inline Callback TRANSFER _Nullable forwardCallback(Callback TRANSFER _Nullable next) {
    return next;
}
