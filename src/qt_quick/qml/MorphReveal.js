.pragma library

// Following the focus through scrolls inside scrolls: only the innermost scroll around the focused item acts, and asks
// each scroll outwards in turn once it has moved itself, so an outer one never places the item by where it was before.

// Brings @p focused into view in @p scroll and in every scroll around it, when @p scroll is the innermost one.
function follow(scroll, focused) {
    let at = focused ? focused.parent : null
    while (at && typeof at.revealRect !== "function")
        at = at.parent
    if (at !== scroll)
        return
    for (; at; at = at.parent) {
        if (typeof at.revealRect === "function")
            at.revealRect(focused, 0, 0, focused.width, focused.height)
    }
}
