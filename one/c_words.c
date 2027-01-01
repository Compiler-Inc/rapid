/* c_words.c: see c_words.h. */
#include "c_words.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* ---- Characters and words ---- */

static bool upper(char c) { return c >= 'A' && c <= 'Z'; }
static bool lower(char c) { return c >= 'a' && c <= 'z'; }
static bool digit(char c) { return c >= '0' && c <= '9'; }
static char low(char c) { return upper(c) ? (char)(c + 32) : c; }

static StrView part(StrView s, uint32_t from, uint32_t to) { return sv_make(s.ptr + from, to - from); }
static StrView from(StrView s, uint32_t at) { return part(s, at, s.len); }

static bool plural(StrView s) { return sv_eq_cstr(s, "s") || sv_eq_cstr(s, "es") || sv_eq_cstr(s, "ies"); }

/* A word is `_`, one large letter with what follows, or an acronym: of URLFor it is URL, of URLs all. */
uint32_t cw_word_end(StrView s, uint32_t at) {
    uint32_t i = at;
    if (s.ptr[i] == '_') return i + 1;
    while (i < s.len && upper(s.ptr[i])) i++;
    if (i - at > 1) {
        uint32_t end = i;
        while (end < s.len && lower(s.ptr[end])) end++;
        if (i == s.len || (plural(part(s, i, end)) && !sv_eq_cstr(part(s, i - 1, end), "Is"))) return end;
        return lower(s.ptr[i]) ? i - 1 : i;
    }
    while (i < s.len && !upper(s.ptr[i]) && s.ptr[i] != '_') i++;
    return i;
}

/* The start of the word that ends at `at`. It is not always one that counting from the front finds. */
static uint32_t word_start(StrView s, uint32_t at) {
    uint32_t i = at;
    while (i && !upper(s.ptr[i - 1]) && s.ptr[i - 1] != '_') i--;
    const bool ends_acronym = i && plural(part(s, i, at));
    if (i < at && !ends_acronym) return i && lower(s.ptr[i]) && s.ptr[i - 1] != '_' ? i - 1 : i;
    if (s.ptr[i - 1] == '_') return i - 1;
    while (i && upper(s.ptr[i - 1])) i--;
    return i;
}

StrView cw_first(StrView s) { return s.len ? part(s, 0, cw_word_end(s, 0)) : s; }
StrView cw_last(StrView s) { return s.len ? from(s, word_start(s, s.len)) : s; }

bool cw_starts(StrView s, StrView word) {
    return s.len >= word.len && word.len && low(s.ptr[0]) == low(word.ptr[0]) && !memcmp(s.ptr + 1, word.ptr + 1, word.len - 1);
}

bool cw_same(StrView a, StrView b) { return a.len == b.len && cw_starts(a, b); }

static bool same(StrView a, const char *b) { return cw_same(a, sv_from_cstr(b)); }

static bool equal_any_case(StrView a, StrView b) { return a.len == b.len && !strncasecmp(a.ptr, b.ptr, a.len); }

static bool ends(StrView s, const char *with) {
    const size_t n = strlen(with);
    return s.len >= n && !memcmp(s.ptr + s.len - n, with, n);
}

/* ---- Parts of speech ---- */

static const char *const prepositions[] = {
    "above", "after", "along", "alongside", "as", "at", "before", "below", "by", "following", "for", "from", "given", "in",
    "including", "inside", "into", "matching", "of", "on", "passing", "preceding", "since", "to", "until", "using", "via",
    "when", "with", "within",};

static const char *const verbs[] = {
    "abbreviate", "accept", "activate", "add", "adjust", "admire", "admit", "advise", "afford", "agree", "alert", "allow",
    "alter", "amuse", "analyse", "analyze", "animate", "announce", "annoy", "answer", "apologise", "appear", "append",
    "applaud", "apply", "apportion", "appreciate", "approve", "argue", "arrange", "arrest", "arrive", "ask", "assign",
    "attach", "attack", "attempt", "attend", "attract", "avoid", "awake", "back", "bake", "balance", "ban", "bang", "bare",
    "bat", "bathe", "battle", "be", "beat", "become", "beg", "begin", "behave", "belong", "bend", "bet", "bid", "bite",
    "bleach", "bless", "blind", "blink", "blot", "blow", "blush", "boast", "boil", "bolt", "bomb", "book", "bore",
    "borrow", "bounce", "bow", "box", "brake", "branch", "break", "breathe", "bring", "broadcast", "bruise", "brush",
    "bubble", "build", "bump", "burn", "bury", "buy", "buzz", "calculate", "call", "camp", "cancel", "capture", "care",
    "carry", "carve", "cast", "catch", "cause", "center", "challenge", "change", "charge", "chase", "cheat", "check",
    "cheer", "chew", "choke", "choose", "chop", "claim", "clap", "clean", "clear", "click", "close", "coach", "coil",
    "collapse", "collect", "colour", "comb", "come", "command", "commit", "communicate", "compare", "compete", "complain",
    "complete", "concentrate", "concern", "confess", "confuse", "connect", "consider", "consist", "contain", "contains",
    "continue", "convert", "copy", "correct", "cost", "cough", "count", "cover", "crack", "crash", "crawl", "cross",
    "crush", "cry", "cure", "curl", "curve", "customize", "cut", "cycle", "dam", "damage", "dance", "dare", "decay",
    "deceive", "decide", "decode", "decorate", "defer", "define", "delay", "delete", "delight", "deliver", "depend",
    "describe", "deselect", "desert", "deserve", "destroy", "detach", "detect", "develop", "dig", "dim", "disagree",
    "disappear", "disapprove", "disarm", "discover", "dislike", "dismiss", "display", "divide", "do", "double", "doubt",
    "drag", "drain", "draw", "dream", "dress", "drink", "drip", "drive", "drop", "drown", "drum", "dry", "duplicate",
    "dust", "earn", "eat", "echo", "edit", "educate", "embarrass", "employ", "empty", "enable", "encode", "encourage",
    "end", "enjoy", "enqueue", "enter", "entertain", "enumerate", "escape", "examine", "excite", "excuse", "execute",
    "exercise", "exist", "expand", "expect", "explain", "explode", "export", "extend", "face", "fade", "fail", "fancy",
    "fasten", "fax", "fear", "feel", "fence", "fetch", "fight", "fill", "film", "find", "finish", "fire", "fit", "fix",
    "flap", "flash", "flatten", "flip", "float", "flood", "flow", "flower", "fly", "focus", "fold", "follow", "fool",
    "force", "forget", "forgive", "form", "found", "freeze", "frighten", "fry", "gain", "gather", "gaze", "generate",
    "get", "give", "glow", "glue", "go", "grab", "grate", "grease", "greet", "grin", "grip", "groan", "grow", "guarantee",
    "guard", "guess", "guide", "hammer", "hand", "handle", "hang", "happen", "harass", "harm", "hate", "haunt", "head",
    "heal", "heap", "hear", "heat", "help", "hide", "highlight", "hit", "hold", "hook", "hop", "hope", "hover", "hug",
    "hum", "hunt", "hurry", "hurt", "identify", "ignore", "imagine", "import", "impress", "improve", "include", "increase",
    "influence", "inform", "inject", "injure", "insert", "instruct", "intend", "interest", "interfere", "interrupt",
    "intersect", "intersects", "introduce", "invent", "invite", "irritate", "itch", "jail", "jam", "jog", "join", "joke",
    "judge", "juggle", "jump", "keep", "kick", "kill", "kiss", "kneel", "knit", "knock", "knot", "know", "label", "land",
    "last", "laugh", "launch", "lay", "lead", "learn", "leave", "lend", "let", "level", "license", "lick", "lie",
    "lighten", "like", "listen", "live", "load", "localize", "lock", "long", "look", "lose", "love", "maintain", "make",
    "man", "manage", "march", "mark", "marry", "match", "mate", "matter", "mean", "measure", "meddle", "meet", "melt",
    "memorise", "mend", "merge", "mess", "milk", "mine", "minus", "miss", "mix", "moan", "moor", "mourn", "move", "muddle",
    "mug", "multiply", "murder", "nail", "nest", "nod", "normalize", "note", "notice", "notify", "number", "obey",
    "observe", "obtain", "occur", "offend", "offer", "open", "order", "overflow", "owe", "own", "pack", "paddle", "paint",
    "park", "part", "pass", "paste", "pat", "pause", "pay", "peck", "pedal", "peel", "peep", "perform", "permit", "phone",
    "pick", "pinch", "pine", "place", "plan", "plant", "play", "please", "plug", "poke", "polish", "pop", "possess",
    "post", "pour", "practice", "practise", "pray", "preach", "precede", "prefer", "preload", "prepare", "prepend",
    "present", "preserve", "press", "pretend", "prevent", "prick", "print", "produce", "program", "promise", "protect",
    "provide", "pull", "pump", "punch", "puncture", "punish", "push", "put", "question", "queue", "race", "radiate",
    "rain", "raise", "reach", "read", "realise", "receive", "recognise", "record", "reduce", "reflect", "refuse",
    "register", "regret", "reign", "reject", "rejoice", "relax", "release", "rely", "remain", "remember", "remind",
    "remove", "repair", "repeat", "replace", "reply", "report", "request", "require", "rescue", "resize", "resolve",
    "retain", "retire", "return", "reverse", "review", "rhyme", "ride", "ring", "rinse", "rise", "risk", "rob", "rock",
    "roll", "rot", "rub", "ruin", "rule", "run", "rush", "sack", "sail", "satisfy", "save", "saw", "say", "scale", "scare",
    "scatter", "scold", "scorch", "scrape", "scratch", "scream", "screw", "scribble", "scroll", "scrub", "seal", "search",
    "see", "select", "sell", "send", "separate", "serve", "settle", "shade", "share", "shave", "shelter", "shiver",
    "shock", "shop", "show", "shrug", "shut", "sigh", "sign", "signal", "sin", "sing", "sip", "sit", "ski", "skip", "slap",
    "sleep", "slip", "slow", "smash", "smell", "smile", "smoke", "snatch", "sneeze", "sniff", "snore", "snow", "soak",
    "soothe", "sound", "spare", "spark", "sparkle", "speak", "spell", "spend", "spill", "spoil", "spot", "spray", "sprout",
    "squash", "squeak", "squeal", "squeeze", "stain", "stamp", "stand", "standardise", "standardize", "stare", "start",
    "stay", "steer", "step", "stir", "stitch", "stop", "store", "strap", "strengthen", "stretch", "strip", "stroke",
    "stuff", "subtract", "succeed", "suck", "suffer", "suggest", "suit", "supply", "support", "suppose", "suppress",
    "surprise", "surround", "suspect", "suspend", "swim", "switch", "take", "talk", "tame", "tap", "taste", "teach",
    "tear", "tease", "telephone", "tell", "tempt", "terrify", "test", "thank", "thaw", "think", "throw", "tick", "tickle",
    "tie", "time", "tip", "tire", "toggle", "touch", "tour", "tow", "trace", "trade", "train", "transform", "translate",
    "transport", "trap", "travel", "traverse", "treat", "tremble", "trick", "trip", "trot", "trouble", "truncate", "trust",
    "try", "tug", "tumble", "turn", "twist", "understand", "undress", "unfasten", "union", "unite", "unload", "unlock",
    "unpack", "untidy", "up", "update", "use", "validate", "vanish", "visit", "wail", "wait", "wake", "walk", "wander",
    "want", "warm", "warn", "wash", "waste", "watch", "water", "wave", "wear", "weigh", "welcome", "whine", "whip",
    "whirl", "whisper", "whistle", "win", "wink", "wipe", "wish", "wobble", "wonder", "work", "worry", "wrap", "wreck",
    "wrestle", "wriggle", "write", "yawn", "yell", "zip", "zoom",};

typedef struct Known { StrView word; } Known;

static int by_word(const void *key, const void *entry) {
    const StrView w = ((const Known *)key)->word;
    const char *k = *(const char *const *)entry;
    const int order = strncasecmp(w.ptr, k, w.len);
    return order ? order : k[w.len] ? -1 : 0;
}

static bool is_among(StrView w, const char *const *list, size_t count) {
    const Known key = {w};
    return w.len && bsearch(&key, list, count, sizeof *list, by_word);
}

#define AMONG(w, list) is_among(w, list, sizeof(list) / sizeof *(list))

CwPart cw_part(StrView w) {
    if (AMONG(w, prepositions)) return CW_PREPOSITION;
    if (AMONG(w, verbs)) return CW_VERB;
    if (w.len > 4 && ends(w, "ing")) {
        const StrView stem = part(w, 0, w.len - 3);
        if (cw_part(stem) == CW_VERB) return CW_GERUND;
        if (stem.ptr[stem.len - 1] != 'e' && stem.len < 64) {   /* hiding */
            char with_e[65];
            memcpy(with_e, stem.ptr, stem.len);
            with_e[stem.len] = 'e';
            if (cw_part(sv_make(with_e, stem.len + 1)) == CW_VERB) return CW_GERUND;
        }
        if (stem.ptr[stem.len - 1] == stem.ptr[stem.len - 2] && cw_part(part(stem, 0, stem.len - 1)) == CW_VERB) return CW_GERUND;
    }
    static const char *const fronts[] = {"auto", "re", "de"};
    for (size_t i = 0; i < sizeof fronts / sizeof *fronts; i++) {
        const uint32_t n = (uint32_t)strlen(fronts[i]);
        if (w.len > n && cw_starts(w, sv_from_cstr(fronts[i])) && cw_part(from(w, n)) == CW_VERB) return CW_VERB;
    }
    return CW_UNKNOWN;
}

/* ---- Case ---- */

static StrView with_first(Arena *arena, StrView s, char first) {
    return sv_from_cstr(one_printf(arena, "%c%.*s", first, (int)s.len - 1, s.ptr + 1));
}

StrView cw_lower_word(Arena *arena, StrView s) {
    if (!s.len || !upper(s.ptr[0]) || (s.len > 1 && upper(s.ptr[1]))) return s;
    return with_first(arena, s, low(s.ptr[0]));
}

StrView cw_sentence(Arena *arena, StrView s) {
    return s.len && lower(s.ptr[0]) ? with_first(arena, s, (char)(s.ptr[0] - 32)) : s;
}

StrView cw_lower_initials(Arena *arena, StrView s) {
    if (!s.len || !upper(s.ptr[0])) return s;
    char *out = one_printf(arena, "%.*s", (int)s.len, s.ptr);
    for (uint32_t i = 0; i < s.len; i++) {
        if (i + 1 < s.len && !upper(s.ptr[i + 1])) {
            const char next = s.ptr[i + 1];
            if (!i || !isalpha((unsigned char)next) || plural(cw_first(from(s, i + 1)))) out[i] = low(s.ptr[i]);
            break;
        }
        out[i] = low(s.ptr[i]);
    }
    return sv_make(out, s.len);
}

bool cw_strip_handler(StrView s, StrView *out) {
    static const char *const tails[] = {"WithCompletionHandler", "WithCompletion", "WithCompletionBlock", "WithBlock",
                                        "WithReplyTo", "WithReply"};
    for (size_t i = 0; i < sizeof tails / sizeof *tails; i++) {
        if (!ends(s, tails[i])) continue;
        *out = part(s, 0, s.len - (uint32_t)strlen(tails[i]));
        return true;
    }
    return false;
}

/* ---- Names against types ---- */

/* URL is said by NSURL, Rect by CGRect, Int by Int32. */
static bool word_says(StrView name, StrView type) {
    if (name.len > type.len) return false;
    if (name.len == type.len) return equal_any_case(name, type);
    const uint32_t more = type.len - name.len;
    if (equal_any_case(from(type, more), name) && !lower(type.ptr[more])) {
        for (uint32_t i = 0; i < name.len; i++) if (lower(type.ptr[i]) || type.ptr[i] == '_') return false;
        return true;
    }
    if (!equal_any_case(part(type, 0, name.len), name)) return false;
    for (uint32_t i = name.len; i < type.len; i++) if (!digit(type.ptr[i])) return false;
    return true;
}

static bool says(StrView name, const char *type) { return word_says(name, sv_from_cstr(type)); }

/* Without the end that says no more than that it is a type. */
static bool shorter_type(StrView *type) {
    const StrView t = *type, last = cw_last(t);
    uint32_t keep = 0;
    if (!t.len) return false;
    if ((sv_eq_cstr(last, "Type") || sv_eq_cstr(last, "Mask")) && t.len > 4) keep = t.len - 4;
    else if (sv_eq_cstr(last, "Ref") && t.len > 3) keep = t.len - 3;
    else if (t.ptr[t.len - 1] == 'D' && t.len > 1 && digit(t.ptr[t.len - 2])) {
        for (keep = t.len - 1; keep && digit(t.ptr[keep - 1]);) keep--;
        *type = part(t, 0, keep);
        return true;
    } else if (t.len > 2 && ends(t, "_t")) keep = t.len - 2;
    if (keep) *type = part(t, 0, keep);
    return keep != 0;
}

/* `stringByAppending` of a string: what is behind the type. The words of the type's end have to be there all. */
static StrView behind_type(StrView name, StrView type) {
    const uint32_t first = cw_word_end(name, 0);
    uint32_t end = type.len, after = 0;                         /* of the last word of the type that says the first word */
    for (; end && !word_says(part(name, 0, first), part(type, word_start(type, end), end)); end = word_start(type, end)) after = end;
    if (!end) return name;
    uint32_t at = first;
    while (end < type.len && at < name.len) {
        const uint32_t type_next = after ? after : cw_word_end(type, end), name_next = cw_word_end(name, at);
        /* The two are compared the other way round, as the stock compiler does it. */
        if (!word_says(part(type, end, type_next), part(name, at, name_next))) break;
        after = 0;
        end = type_next;
        at = name_next;
    }
    return end == type.len ? from(name, at) : name;
}

static StrView omit_front(StrView name, CwType type) {
    if (!type.name.len || !name.len) return name;
    const StrView rest = behind_type(name, type.name);
    if (rest.len == name.len) return name;
    const StrView first = cw_first(rest);
    if (cw_part(first) != CW_PREPOSITION || rest.len <= first.len) return name;
    if (sv_eq_cstr(first, "By") && ends(cw_first(from(rest, first.len)), "ing")) return from(rest, first.len);
    return rest;
}

static bool is_member_name(StrView n) {
    return !sv_eq_cstr(n, "init") && !sv_eq_cstr(n, "Protocol") && !sv_eq_cstr(n, "self") && !sv_eq_cstr(n, "Type");
}

/* A name that says nothing. */
static bool is_vacuous(StrView n) { return same(n, "get") || same(n, "for") || same(n, "set") || same(n, "using") || same(n, "with"); }

/* `removeGestureRecognizer:` beside a property `gestureRecognizers` keeps its words. */
static bool names_property(Arena *arena, StrView text, const CwProperties *all) {
    if (!all || !text.len) return false;
    const StrView name = cw_lower_word(arena, text);
    if (all->has(all->ctx, name)) return true;
    if (name.ptr[name.len - 1] == 'y') {
        return all->has(all->ctx, sv_from_cstr(one_printf(arena, "%.*sies", (int)name.len - 1, name.ptr)));
    }
    return all->has(all->ctx, sv_from_cstr(one_printf(arena, "%.*ss", (int)name.len, name.ptr))) ||
           all->has(all->ctx, sv_from_cstr(one_printf(arena, "%.*ses", (int)name.len, name.ptr)));
}

typedef enum Role { BASE, FIRST, LATER, PROPERTY, PARTIAL } Role;

static StrView omit_end(Arena *arena, StrView name, CwType type, Role role, const CwProperties *all);

/* Where the words at the end of `name` start that `type` says. `*behind`: the end of the word that starts there. */
static uint32_t match_end(Arena *arena, StrView name, CwType type, const CwProperties *all, uint32_t *behind) {
    uint32_t n = name.len, t = type.name.len;
    *behind = n;
    while (n && t) {
        const uint32_t n0 = word_start(name, n), t0 = word_start(type.name, t);
        const StrView word = part(name, n0, n), said = part(type.name, t0, t);
        if (word_says(word, said)) { *behind = n; n = n0; t = t0; continue; }
        if ((says(word, "Indexes") || says(word, "Indices")) && sv_eq_cstr(said, "Set") && t0) {
            const uint32_t before = word_start(type.name, t0);
            if (word_says(sv_from_cstr("Index"), part(type.name, before, t0))) { *behind = n; n = n0; t = before; continue; }
        }
        if (says(word, "Index") && (word_says(sv_from_cstr("Int"), said) || word_says(sv_from_cstr("Integer"), said))) {
            *behind = n; n = n0; t = t0;
            continue;
        }
        if (word_says(sv_from_cstr("Object"), said) && says(word, "Value") && n0) {
            const uint32_t before = word_start(name, n0);
            if (says(part(name, before, n0), "Object")) { *behind = n0; n = before; t = t0; continue; }
        }
        if (type.element.len && word.len > 2 && word.ptr[word.len - 1] == 's') {
            const StrView one = part(name, 0, n - 1), rest = omit_end(arena, one, (CwType){.name = type.element}, PARTIAL, all);
            if (rest.len != one.len) {
                *behind = 0;
                n = rest.len;
                continue;
            }
        }
        if (n == name.len && shorter_type(&type.name)) { t = type.name.len; continue; }
        break;
    }
    if (!*behind && n < name.len) *behind = cw_word_end(name, n);
    return n;
}

static StrView omit_self(Arena *arena, StrView name, CwType type, const CwProperties *all) {
    uint32_t start = 0, end = 0, behind;
    if (!name.len || !type.name.len) return name;
    type.element = sv_empty();
    for (uint32_t at = name.len; at && !end; at = word_start(name, at)) {
        const uint32_t match = match_end(arena, part(name, 0, at), type, all, &behind);
        if (match != at) { start = match; end = at; }
        else while (shorter_type(&type.name)) { }
    }
    if (!end || !start) return name;
    if (end == name.len && cw_word_end(name, start) == name.len && sv_eq_cstr(from(name, start), "Error")) return name;
    if (cw_part(part(name, word_start(name, start), start)) != CW_VERB) return name;
    /* Text of the length of `end` from `start` on, not up to `end`: so does the stock compiler. */
    const uint32_t shown = name.len - start < end ? name.len - start : end;
    if (names_property(arena, sv_make(name.ptr + start, shown), all)) return name;
    const StrView out = sv_from_cstr(one_printf(arena, "%.*s%.*s", (int)start, name.ptr, (int)(name.len - end), name.ptr + end));
    return is_member_name(out) && !is_vacuous(out) ? out : name;
}

static StrView omit_end(Arena *arena, StrView name, CwType type, Role role, const CwProperties *all) {
    if (!name.len || !type.name.len) return name;
    uint32_t behind;
    const uint32_t at = match_end(arena, name, type, all, &behind);
    if (at == name.len) return name;
    if (!at) return role == PARTIAL || role == FIRST ? sv_empty() : name;
    if (behind == name.len && sv_eq_cstr(part(name, at, behind), "Error")) return name;
    const uint32_t before = word_start(name, at);
    const CwPart speech = cw_part(part(name, before, at));
    if (role != PROPERTY && speech == CW_UNKNOWN) return name;
    if (role == BASE && speech == CW_PREPOSITION && !before) return name;
    if (role == BASE && speech != CW_PREPOSITION && names_property(arena, from(name, at), all)) return name;
    const StrView out = part(name, 0, at);
    if ((role == BASE || role == PROPERTY) && (!is_member_name(out) || is_vacuous(out))) return name;
    return out;
}

/* ---- The label of the first argument ---- */

/* The word that ends at the returned place is the last preposition; 0: there is none. */
static uint32_t last_preposition(StrView s, uint32_t end, bool again) {
    while (end && cw_part(part(s, word_start(s, end), end)) != CW_PREPOSITION) end = word_start(s, end);
    if (!again && end && same(part(s, word_start(s, end), end), "of")) {
        const uint32_t other = last_preposition(s, word_start(s, end), true);
        const StrView word = other ? part(s, word_start(s, other), other) : sv_empty();
        if (other && !same(word, "of") && !same(word, "for")) return other;
    }
    return end;
}

static bool belongs_behind(StrView word, StrView preposition) {
    if (same(preposition, "with")) return same(word, "error") || same(word, "no");
    if (same(preposition, "to")) return same(word, "visible") || same(word, "backing");
    return same(preposition, "from") && same(word, "backing");
}

static bool extends_preposition(StrView before, StrView preposition) {
    static const char *const pairs[][2] = {
        {"compatible", "with"}, {"best", "matching"}, {"according", "to"}, {"bound", "by"}, {"separated", "by"}};
    for (size_t i = 0; i < sizeof pairs / sizeof *pairs; i++) if (same(before, pairs[i][0]) && same(preposition, pairs[i][1])) return true;
    return false;
}

/* `with` and `using` in front of what is a function or can be left out say nothing. */
static bool says_nothing(StrView preposition, StrView behind, const CwType *param) {
    if (!same(preposition, "with") && !same(preposition, "using")) return false;
    if (same(preposition, "with") && behind.len && same(cw_first(behind), "zone")) return false;
    return param->has_default || param->is_function;
}

static bool split_at_preposition(StrView *base, StrView *arg, const CwType *param) {
    const StrView s = *base;
    uint32_t end = last_preposition(s, s.len, false);
    if (!end) return false;
    uint32_t start = word_start(s, end);
    StrView preposition = part(s, start, end);
    if (start && same(preposition, "in") && same(part(s, word_start(s, start), start), "plug")) return false;
    if (end < s.len) {                                          /* the word behind it, found from the back */
        uint32_t next = s.len;
        while (word_start(s, next) > end) next = word_start(s, next);
        if (belongs_behind(part(s, end, next), preposition)) return false;
    }
    if (start && extends_preposition(part(s, word_start(s, start), start), preposition)) {
        start = word_start(s, start);
        preposition = part(s, start, end);
    }
    const StrView behind = from(s, end);
    const bool drops = says_nothing(preposition, behind, param);
    const bool moves = !sv_eq_cstr(behind, "X") && !sv_eq_cstr(behind, "Y") && !sv_eq_cstr(behind, "Z");
    uint32_t label = moves ? start : end, keep = label;
    if (drops && moves) label += preposition.len;
    else if (drops) keep -= preposition.len;
    if (!keep) return false;
    const StrView left = part(s, 0, keep);
    uint32_t at = cw_word_end(left, 0);
    const bool vacuous = is_vacuous(part(left, 0, at));
    if (vacuous || !is_member_name(part(left, 0, at))) {
        if (at == left.len) return false;
        at = cw_word_end(left, at);
        if (at == left.len && vacuous) return false;
    }
    *arg = from(s, label);
    *base = left;
    return true;
}

static void split_first_argument(CwNames *n, const CwCall *c) {
    if (!n->arg_count || n->args[0].len || !n->base.len) return;
    const CwType *param = &c->params[0];
    if (param->is_bool && sv_eq_cstr(cw_last(n->base), "Animated")) {
        n->base.len -= (uint32_t)strlen("Animated");
        n->args[0] = sv_from_cstr("animated");
        return;
    }
    if (sv_eq_cstr(cw_first(n->base), "set")) return;
    if (sv_eq_cstr(c->first_param, "sender") && sv_eq_cstr(cw_last(param->name), "Object")) return;
    (void)split_at_preposition(&n->base, &n->args[0], param);
}

/* ---- All of it ---- */

static bool same_type(CwType a, CwType b) {
    return sv_eq(a.name, b.name) && (!a.element.len || !b.element.len || sv_eq(a.element, b.element));
}

static void lower_all(Arena *arena, CwNames *n) {
    n->base = cw_lower_initials(arena, n->base);
    for (uint32_t i = 0; i < n->arg_count; i++) n->args[i] = cw_lower_initials(arena, n->args[i]);
}

/* What only the async form of a method loses. */
static void omit_async(Arena *arena, CwNames *n, const CwCall *c) {
    static const char how[] = "Asynchronously";
    StrView rest;
    if (!c->is_async) return;
    if (!c->handler && cw_strip_handler(n->base, &rest)) n->base = rest;
    if (sv_eq_cstr(cw_last(n->base), how) && n->base.len > sizeof how - 1) n->base.len -= (uint32_t)(sizeof how - 1);
    if (c->handler && c->handler_name.len && cw_strip_handler(c->handler_name, &rest)) {
        const StrView more = cw_sentence(arena, rest);
        n->base = sv_from_cstr(one_printf(arena, "%.*s%.*s", (int)n->base.len, n->base.ptr, (int)more.len, more.ptr));
    }
}

void cw_omit(Arena *arena, CwNames *n, const CwCall *c) {
    const CwType result = c->returns_self ? c->context : c->result;
    const bool own = same_type(result, c->context);
    if (own) n->base = omit_front(n->base, c->context);
    if (!c->is_property) n->base = omit_self(arena, n->base, c->context, c->properties);
    if (!c->param_count) {
        if (own) n->base = omit_end(arena, n->base, result, PROPERTY, c->properties);
        lower_all(arena, n);
        return;
    }
    if (sv_eq_cstr(cw_first(n->base), "set")) n->base = omit_end(arena, n->base, c->context, PROPERTY, c->properties);
    if (c->is_async && sv_eq_cstr(cw_first(n->base), "get") && n->base.len > 3) n->base = from(n->base, 3);
    split_first_argument(n, c);
    omit_async(arena, n, c);
    for (uint32_t i = 0; i < n->arg_count && i < c->param_count; i++) {
        const Role role = i ? LATER : !n->args[0].len ? BASE : sv_eq_cstr(n->base, "init") || c->params[0].has_default ? LATER : FIRST;
        StrView *name = role == BASE ? &n->base : &n->args[i];
        *name = omit_end(arena, *name, c->params[i], role, role == BASE ? c->properties : NULL);
    }
    lower_all(arena, n);
}
